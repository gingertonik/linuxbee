// LOCKED ACCEPTANCE TEST (N-5a: the loopback relay). Written by the planner, not the builder. The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is reported,
// with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-RELAY, RM-RESUME, RM-PREFETCH). The relay's client here is the
// test, through QNetworkAccessManager, as ffmpeg will be; the server is the fake, in this process
// (LINUXBEE_REMOTE_ONLY is 127.0.0.1). The songs are random bytes: the relay passes bytes, it does not decode.
// RM-RELAY: the relay serves from a thread of its own, so some helpers here block the test's thread while a
// client waits on it (as ffmpeg does, in a process of its own).
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTcpSocket>
#include <QtTest>

#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <optional>
#include <sys/socket.h>

#include "remote/relay.h"
#include "remote/remote.h"
#include "support/fakesubsonic.h"

// Every socket of this program is made here, Qt's too. While g_smallBuffers is set each gets buffers of 64 KiB (Linux doubles that), which
// then do not grow; a connection taken by a listening socket has that one's.
static std::atomic<bool> g_smallBuffers { false };
static std::atomic<int> g_small { 0 };
extern "C" __attribute__((visibility("default"))) int socket(int domain, int type, int protocol) noexcept
{
    using Real = int (*)(int, int, int);
    static const Real real = reinterpret_cast<Real>(::dlsym(RTLD_NEXT, "socket"));
    const int fd = real(domain, type, protocol);
    if (fd >= 0 && g_smallBuffers) {
        const int size = 64 * 1024;
        if (::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof size) == 0 && ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size) == 0)
            ++g_small;
    }
    return fd;
}

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

QByteArray noise(qsizetype size, quint32 seed)
{
    QRandomGenerator random(seed);
    QByteArray out(size, Qt::Uninitialized);
    QList<quint32> words(size / 4 + 1);
    random.fillRange(words.data(), words.size());
    std::memcpy(out.data(), words.constData(), size_t(size));
    return out;
}

// A fake with songs s0, s1, s2 of 3 MB, 1 MB and 2 MB of their own bytes.
void withAudio(FakeSubsonic &fake)
{
    fake.fill(3);
    fake.songs[0].audio = noise(3 * 1000 * 1000, 1);
    fake.songs[1].audio = noise(1000 * 1000, 2);
    fake.songs[2].audio = noise(2 * 1000 * 1000, 3);
}

struct Fetched {
    int status = 0;
    QByteArray body;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    qint64 declared = -1; // Content-Length
    QByteArray contentRange;
    qint64 ms = 0;
    qint64 firstByteMs = -1; // when the first body bytes came
};

Fetched fetch(const QString &address, const QByteArray &range = {}, int timeoutMs = 60000)
{
    QNetworkAccessManager manager;
    QNetworkRequest request { QUrl(address) };
    if (!range.isEmpty())
        request.setRawHeader("Range", range);
    QElapsedTimer clock;
    clock.start();
    QNetworkReply *reply = manager.get(request);
    Fetched out;
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [&out, reply, &clock] {
        if (out.firstByteMs < 0)
            out.firstByteMs = clock.elapsed();
        out.body += reply->readAll();
    });
    while (!reply->isFinished() && clock.elapsed() < timeoutMs)
        QTest::qWait(10);
    if (!reply->isFinished())
        reply->abort(); // reported below as an error, with what came
    out.body += reply->readAll();
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.error = reply->error();
    out.declared = reply->header(QNetworkRequest::ContentLengthHeader).isValid()
        ? reply->header(QNetworkRequest::ContentLengthHeader).toLongLong()
        : -1;
    out.contentRange = reply->rawHeader("Content-Range");
    out.ms = clock.elapsed();
    delete reply;
    return out;
}

// What a raw connection to the relay's port is answered for a path; nothing parsed but the status line.
QByteArray rawStatus(quint16 port, const QByteArray &path)
{
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!socket.waitForConnected(5000))
        return "no connection";
    socket.write("GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    QByteArray got;
    QElapsedTimer clock;
    clock.start();
    while (!got.contains("\r\n") && clock.elapsed() < 5000) {
        socket.waitForReadyRead(200);
        got += socket.readAll();
    }
    return got.left(got.indexOf("\r\n"));
}

}

class RemoteRelayTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void anAddressIsLoopbackAndItsOwn();
    void itListensOnLoopbackOnly();
    void aSlowClientHoldsTheServerBack();
    void aRangePastTheEndEndsThatReadOnly();
    void onlyAnAddressHandedOutIsServed();
    void theBytesAreTheServersAndTheKeyIsNeverInAnAddress();
    void aRangeIsPassedOn();
    void aShortBreakIsResumedExactly();
    void aLongBreakFails();
    void aRefusedKeyFails();
    void aServerTheClientMayNotReachGetsNoAddress();
    void aPrefetchedSongStartsAtOnce();
};

void RemoteRelayTest::anAddressIsLoopbackAndItsOwn()
{
    // RM-RELAY: 127.0.0.1, a port the system picks, and a fresh 128-bit token for every address.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    Relay relay;
    QString error;
    QVERIFY2(relay.listen(&error), qPrintable(error));
    QVERIFY(relay.port() != 0);
    const Server server { s(u"n1"), fake.url(), fake.key };
    const QString a = relay.open(server, s(u"s0"));
    const QString b = relay.open(server, s(u"s0"));
    const QRegularExpression shape(s(u"^http://127\\.0\\.0\\.1:%1/[0-9a-f]{32}$").arg(relay.port()));
    QVERIFY2(shape.match(a).hasMatch(), qPrintable(a));
    QVERIFY2(shape.match(b).hasMatch(), qPrintable(b));
    QVERIFY(a != b);
    QCOMPARE(relay.state(a), Relay::State::Open);
    QVERIFY(relay.failure(a).isEmpty());
    QVERIFY(fake.requests.isEmpty()); // open asks the server nothing
    QVERIFY(relay.open(server, QString()).isEmpty());
}

void RemoteRelayTest::onlyAnAddressHandedOutIsServed()
{
    // RM-RELAY: any other path is answered 404 and the server is asked nothing; a released address too.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s1"));
    const QString token = QUrl(a).path();
    QByteArray other = token.toLatin1();
    other[other.size() - 1] = other.at(other.size() - 1) == '0' ? '1' : '0';
    for (const QByteArray &path : { QByteArray("/"), other, QByteArray("/rest/stream?id=s1"), token.toLatin1() + "x",
             token.toUpper().toLatin1() })
        QVERIFY2(rawStatus(relay.port(), path).contains(" 404 "), path.constData());
    QVERIFY(fake.requests.isEmpty());
    relay.release(a);
    QCOMPARE(relay.state(a), Relay::State::Unknown);
    QVERIFY(rawStatus(relay.port(), token.toLatin1()).contains(" 404 "));
    QVERIFY(fake.requests.isEmpty());
}

void RemoteRelayTest::theBytesAreTheServersAndTheKeyIsNeverInAnAddress()
{
    // RM-RELAY: the song's bytes, exactly; the server is asked `stream` by POST, with the key in the body
    // only, for `format=raw`. The key is in no address: not the relay's, not the server's request line.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    QVERIFY(!a.contains(fake.key));
    const Fetched f = fetch(a);
    QCOMPARE(f.status, 200);
    QCOMPARE(f.error, QNetworkReply::NoError);
    QCOMPARE(f.body.size(), fake.songs[0].audio.size());
    QVERIFY(f.body == fake.songs[0].audio);
    const QList<FakeSubsonic::Request> asked = fake.requestsTo(s(u"stream"));
    QCOMPARE(asked.size(), 1);
    QCOMPARE(asked[0].method, QByteArray("POST"));
    QCOMPARE(asked[0].query.queryItemValue(s(u"id")), s(u"s0"));
    QCOMPARE(asked[0].query.queryItemValue(s(u"format")), s(u"raw"));
    QCOMPARE(asked[0].query.queryItemValue(s(u"apiKey")), fake.key);
    QVERIFY(!asked[0].urlQuery.hasQueryItem(s(u"apiKey")));
    QCOMPARE(relay.state(a), Relay::State::Open);
}

void RemoteRelayTest::aRangeIsPassedOn()
{
    // RM-RELAY: a Range asked of the relay is asked of the server, and its 206 passed back.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    const Fetched tail = fetch(a, "bytes=2500000-");
    QCOMPARE(tail.status, 206);
    QVERIFY(tail.body == fake.songs[0].audio.mid(2500000));
    QCOMPARE(tail.contentRange, QByteArray("bytes 2500000-2999999/3000000"));
    const Fetched piece = fetch(a, "bytes=1000-1999");
    QCOMPARE(piece.status, 206);
    QVERIFY(piece.body == fake.songs[0].audio.mid(1000, 1000));
    const QList<FakeSubsonic::Request> asked = fake.requestsTo(s(u"stream"));
    QCOMPARE(asked.size(), 2);
    QCOMPARE(asked[0].range, QByteArray("bytes=2500000-"));
    QCOMPARE(asked[1].range, QByteArray("bytes=1000-1999"));
}

void RemoteRelayTest::aShortBreakIsResumedExactly()
{
    // RM-RESUME: the server's answer breaks at 40 %, and it refuses for 2 s; the relay asks again from the
    // byte it reached, and the client sees one whole, exact answer.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    fake.cutAtPercent = 40;
    fake.refuseForMs = 2000;
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    const Fetched f = fetch(a);
    QCOMPARE(f.error, QNetworkReply::NoError);
    QCOMPARE(f.status, 200);
    QVERIFY(f.body == fake.songs[0].audio);
    QCOMPARE(relay.state(a), Relay::State::Open);
    const QList<FakeSubsonic::Request> asked = fake.requestsTo(s(u"stream"));
    QVERIFY(asked.size() >= 2);
    // It asks again from no later than the break (1,200,000), and from no earlier than it must: the bytes
    // already passed on are what the client has, and the client's bytes are exact (above).
    const QByteArray resumed = asked.last().range;
    QVERIFY2(resumed.startsWith("bytes=") && resumed.endsWith("-"), resumed.constData());
    const qint64 from = resumed.mid(6, resumed.size() - 7).toLongLong();
    QVERIFY2(from > 0 && from <= 1200000, resumed.constData());
    QVERIFY(f.ms >= 2000);
}

void RemoteRelayTest::aLongBreakFails()
{
    // RM-RESUME: a break longer than the resume time ends the client's answer before its length, and the
    // address fails with the words. (The test shortens 15 s to 1.5 s, and the refusal to 4 s.)
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    fake.cutAtPercent = 40;
    fake.refuseForMs = 4000;
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY(f.body.size() < fake.songs[0].audio.size());
    QVERIFY(f.body == fake.songs[0].audio.left(f.body.size())); // what came was right
    QVERIFY(f.error != QNetworkReply::NoError || f.body.size() < f.declared);
    QCOMPARE(relay.state(a), Relay::State::Failed);
    QCOMPARE(relay.failure(a), s(u"The server could not be reached."));
    QVERIFY2(f.ms < 3900, qPrintable(QString::number(f.ms))); // it gave up at its own time, not the server's
    QVERIFY2(f.ms >= 1500, qPrintable(QString::number(f.ms))); // and not before it (a precise timer)
}

void RemoteRelayTest::aRefusedKeyFails()
{
    // RM-RELAY: the server refuses the key (an answer that is not the song's bytes): the client gets no
    // bytes and an error status, and the address fails with RM-AUTH's words.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    fake.authError = 44;
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY(f.status >= 400);
    QVERIFY(!f.body.startsWith(fake.songs[0].audio.left(16)));
    QCOMPARE(relay.state(a), Relay::State::Failed);
    QCOMPARE(relay.failure(a), s(u"Navidrome refused the key."));
    QCOMPARE(fake.requestsTo(s(u"stream")).size(), 1); // RM-AUTH: never asked again
    // The whole server, not that address only: no address for it now, and a prefetch asks nothing.
    const Server server { s(u"n1"), fake.url(), fake.key };
    QVERIFY(relay.open(server, s(u"s1")).isEmpty());
    relay.prefetch(server, s(u"s2"));
    QTest::qWait(300);
    QCOMPARE(fake.requestsTo(s(u"stream")).size(), 1);
}

void RemoteRelayTest::aServerTheClientMayNotReachGetsNoAddress()
{
    // RM-RELAY, RM-ONLY, RM-HTTP: no address for a server the client may not reach.
    Relay relay;
    QVERIFY(relay.listen());
    QVERIFY(relay.open({ s(u"n1"), QUrl(s(u"http://192.0.2.7:4533")), s(u"nds_Any0000000000000000000") }, s(u"s0"))
                .isEmpty());
    QVERIFY(relay.open({ s(u"n1"), QUrl(s(u"ftp://127.0.0.1:4533")), s(u"nds_Any0000000000000000000") }, s(u"s0"))
                .isEmpty());
}

void RemoteRelayTest::aPrefetchedSongStartsAtOnce()
{
    // RM-PREFETCH: every stream answer waits 1.5 s at the server; once its head is held, an address opened
    // later for the song gives its first MiB at once, exactly.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    fake.streamDelayMs = 1500;
    Relay relay;
    QVERIFY(relay.listen());
    const Server server { s(u"n1"), fake.url(), fake.key };
    relay.prefetch(server, s(u"s2"));
    QTRY_COMPARE_WITH_TIMEOUT(fake.requestsTo(s(u"stream")).size(), 1, 5000);
    QTest::qWait(2500); // the head has come
    const QString a = relay.open(server, s(u"s2"));
    const Fetched head = fetch(a, "bytes=0-1048575");
    QCOMPARE(head.status, 206);
    QVERIFY(head.body == fake.songs[2].audio.left(1048576));
    QVERIFY2(head.ms < 700, qPrintable(QString::number(head.ms)));
    QCOMPARE(fake.requestsTo(s(u"stream")).size(), 1); // the head only
    // ffmpeg opens with `bytes=0-`: the head at once, then the rest from the server, from the byte after it.
    const Fetched whole = fetch(a, "bytes=0-");
    QCOMPARE(whole.status, 206);
    QVERIFY(whole.body == fake.songs[2].audio);
    QVERIFY2(whole.firstByteMs >= 0 && whole.firstByteMs < 700, qPrintable(QString::number(whole.firstByteMs)));
    // From the byte after the head, to the end: open, or closed at the song's last byte.
    const QByteArray rest = fake.requestsTo(s(u"stream")).last().range;
    QVERIFY2(rest == "bytes=1048576-" || rest == "bytes=1048576-1999999", rest.constData());
}

void RemoteRelayTest::itListensOnLoopbackOnly()
{
    // RM-RELAY: its port takes connections on 127.0.0.1 only. Linux sends all of 127/8 to the loopback
    // device, so a relay bound to any address would take 127.0.0.2 too; this one refuses it.
    Relay relay;
    QVERIFY(relay.listen());
    QTcpSocket other;
    other.connectToHost(QHostAddress(s(u"127.0.0.2")), relay.port());
    QVERIFY(!other.waitForConnected(3000));
    QTcpSocket own;
    own.connectToHost(QHostAddress::LocalHost, relay.port());
    QVERIFY(own.waitForConnected(3000));
}

void RemoteRelayTest::aSlowClientHoldsTheServerBack()
{
    // RM-RELAY: bytes are passed as the client takes them. A client that takes none holds the relay at a
    // bound (8 MiB of one answer), and the relay then holds the server back. The system's buffers between them
    // would hold up to 56 MB more, by the machine's settings: here they are small, 2 MB for all of them is
    // ample, and what has left the server after 2 s is what the relay holds.
    g_smallBuffers = true;
    const auto usual = qScopeGuard([] { g_smallBuffers = false; });
    g_small = 0;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(1);
    fake.songs[0].audio = noise(64 * 1000 * 1000, 9);
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s0"));
    QTcpSocket client;
    client.setReadBufferSize(64 * 1024);
    client.connectToHost(QHostAddress::LocalHost, relay.port());
    QVERIFY(client.waitForConnected(3000));
    client.write("GET " + QUrl(a).path().toLatin1() + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    client.flush();
    QTRY_COMPARE_WITH_TIMEOUT(fake.requestsTo(s(u"stream")).size(), 1, 5000);
    QTest::qWait(2000);
    const qint64 unsent = fake.streamUnsent();
    QVERIFY2(g_small >= 4, qPrintable(QString::number(g_small))); // the fake's, the relay's two and the client's
    const qint64 left = 64 * 1000 * 1000 - unsent;
    QVERIFY2(left > 0 && left < 8 * 1024 * 1024 + 2 * 1000 * 1000, qPrintable(QString::number(left)));
}

void RemoteRelayTest::aRangePastTheEndEndsThatReadOnly()
{
    // RM-RELAY: a range past the song's end is the server's 416, passed back with its Content-Range; that
    // read ends, and the address stays open and is served after it.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    withAudio(fake);
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), fake.url(), fake.key }, s(u"s1"));
    const Fetched past = fetch(a, "bytes=5000000-");
    QCOMPARE(past.status, 416);
    QCOMPARE(past.contentRange, QByteArray("bytes */1000000"));
    QCOMPARE(relay.state(a), Relay::State::Open);
    const Fetched again = fetch(a);
    QCOMPARE(again.status, 200);
    QVERIFY(again.body == fake.songs[1].audio);
}

QTEST_MAIN(RemoteRelayTest)
#include "tst_remote_relay.moc"
