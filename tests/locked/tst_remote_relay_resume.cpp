// LOCKED ACCEPTANCE TEST (N-5a round 2: a resumed answer is the same song, and a break before the first byte
// is resumed; with the planner's rows for three faults no row caught: bytes skipped at a break for a slow
// reader, a Range the relay cannot read, and a relay that never gives up). Written by the reviewer and the
// planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md, RM-RESUME (as amended by this package). The server here is a small
// stream server of this file's own, on 127.0.0.1, whose song is replaced after its first answer: Navidrome's
// `format=raw` serves the file as it is on disk, and a file replaced (retagged, re-ripped) while it plays is
// another song from that moment. The relay must never pass on the new song's bytes after the old one's.
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

#include <cstring>

#include "remote/relay.h"
#include "remote/remote.h"

using namespace linuxbee;
using namespace linuxbee::remote;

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

QByteArray n(qint64 value)
{
    return QByteArray::number(value);
}

// A `stream` server whose song is `first` for its first answer and `later` for every answer after it. It
// honours `Range`, and `If-Range` when `honoursIfRange` (as Go's http.ServeContent, which Navidrome uses).
class ChangingServer : public QObject {
public:
    QByteArray first, later;
    QByteArray firstTag = "\"one\"", laterTag = "\"two\"";
    qint64 cutAt = -1; // the first answer ends after this many bytes of its body
    bool cutEvery = false; // (planner) every answer ends there, not the first only
    bool honoursIfRange = true;
    bool sendsTag = true; // false: no ETag (and no Last-Modified) on any answer
    QList<QByteArray> ranges; // the Range of each request, as sent
    QList<QByteArray> ifRanges; // the If-Range of each request, as sent; empty when none
    int answers = 0;

    bool listen()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (m_server.hasPendingConnections())
                take(m_server.nextPendingConnection());
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }
    QUrl url() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort())); }

private:
    QTcpServer m_server;

    void take(QTcpSocket *socket)
    {
        auto *in = new QByteArray;
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket, in] {
            *in += socket->readAll();
            const qsizetype end = in->indexOf("\r\n\r\n");
            if (end < 0)
                return;
            qint64 length = 0;
            QByteArray range, ifRange;
            for (const QByteArray &raw : in->left(end).split('\n')) {
                const QByteArray line = raw.trimmed();
                const QByteArray low = line.toLower();
                if (low.startsWith("content-length:"))
                    length = line.mid(15).trimmed().toLongLong();
                else if (low.startsWith("range:"))
                    range = line.mid(6).trimmed();
                else if (low.startsWith("if-range:"))
                    ifRange = line.mid(9).trimmed();
            }
            if (in->size() < end + 4 + length)
                return;
            in->clear();
            answer(socket, range, ifRange);
        });
        connect(socket, &QTcpSocket::disconnected, socket, [socket, in] {
            delete in;
            socket->deleteLater();
        });
    }

    void answer(QTcpSocket *socket, const QByteArray &range, const QByteArray &ifRange)
    {
        ranges << range;
        ifRanges << ifRange;
        const bool before = answers++ == 0;
        const QByteArray &song = before ? first : later;
        const QByteArray &tag = before ? firstTag : laterTag;
        qint64 from = 0, to = song.size() - 1;
        const bool partial = range.startsWith("bytes=") && (!honoursIfRange || ifRange.isEmpty() || ifRange == tag);
        if (partial) {
            const QList<QByteArray> ends = range.mid(6).split('-');
            from = ends.value(0).toLongLong();
            if (!ends.value(1).isEmpty())
                to = qMin(to, ends.value(1).toLongLong());
        }
        QByteArray head = partial ? "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + n(from) + '-' + n(to) + '/'
                + n(song.size()) + "\r\n"
                                  : QByteArray("HTTP/1.1 200 OK\r\n");
        head += "Content-Type: audio/flac\r\nAccept-Ranges: bytes\r\nConnection: close\r\n";
        if (sendsTag)
            head += "ETag: " + tag + "\r\n";
        head += "Content-Length: " + n(to - from + 1) + "\r\n\r\n";
        QByteArray body = song.mid(from, to - from + 1);
        if ((before || cutEvery) && cutAt >= 0)
            body.truncate(cutAt);
        socket->write(head + body);
        socket->disconnectFromHost();
    }
};

struct Fetched {
    int status = 0;
    QByteArray body;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    qint64 declared = -1;
};

Fetched fetch(const QString &address, const QByteArray &range = {})
{
    QNetworkAccessManager manager;
    QNetworkRequest request { QUrl(address) };
    if (!range.isEmpty())
        request.setRawHeader("Range", range);
    QElapsedTimer clock;
    clock.start();
    QNetworkReply *reply = manager.get(request);
    Fetched out;
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [&out, reply] { out.body += reply->readAll(); });
    while (!reply->isFinished() && clock.elapsed() < 30000)
        QTest::qWait(10);
    if (!reply->isFinished())
        reply->abort();
    out.body += reply->readAll();
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.error = reply->error();
    out.declared = reply->header(QNetworkRequest::ContentLengthHeader).isValid()
        ? reply->header(QNetworkRequest::ContentLengthHeader).toLongLong()
        : -1;
    delete reply;
    return out;
}

// What the client got is the first song's bytes only, cut before their length: never a byte of the second.
bool notSpliced(const Fetched &f, const QByteArray &first)
{
    return first.startsWith(f.body) && (f.error != QNetworkReply::NoError || f.body.size() < f.declared);
}

}

class RemoteRelayResumeTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aSongOfAnotherSizeIsNotSpliced();
    void aSongOfAnotherSizeWithNoTagIsNotSpliced();
    void aSongWithAnotherTagIsNotSpliced();
    void theHeldHeadIsNotSplicedToAnotherSong();
    void aBreakBeforeTheFirstByteIsResumed();
    void aSlowReaderGetsEveryByteAcrossABreak();
    void aRangeTheRelayCannotReadIsNotSentOn();
    void aServerThatBreaksAfterEveryHeadIsGivenUp();
};

void RemoteRelayResumeTest::aSongOfAnotherSizeIsNotSpliced()
{
    // RM-RESUME: the song is replaced during a break by one of another size; the server honours If-Range.
    // The client gets the first song's bytes up to the break and an answer cut before its length; the
    // address fails with the words.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 1);
    server.later = noise(4 * 1000 * 1000, 2);
    server.cutAt = 1500 * 1000;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_ResumeKey000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QVERIFY(server.answers >= 2); // it did ask again
    // Every resume (a request with a Range past byte 0) carries the first answer's tag. (Planner: not "the
    // second request", which 1 run in 50 was a fresh request with no Range at all: a new client request on the
    // address, not a resume, as Qt's client may resend once when its connection drops.)
    int resumes = 0;
    for (qsizetype i = 0; i < server.ranges.size(); ++i) {
        const QByteArray range = server.ranges.at(i);
        if (!range.startsWith("bytes=") || range.startsWith("bytes=0-"))
            continue;
        ++resumes;
        QCOMPARE(server.ifRanges.value(i), QByteArray("\"one\""));
    }
    QVERIFY(resumes >= 1);
    QCOMPARE(relay.state(a), Relay::State::Failed);
    QCOMPARE(relay.failure(a), s(u"The server could not be reached."));
}

void RemoteRelayResumeTest::aSongOfAnotherSizeWithNoTagIsNotSpliced()
{
    // RM-RESUME: a server that sends no validator at all; the song is replaced by one of another size. The
    // resumed answer's total tells them apart.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 8);
    server.later = noise(4 * 1000 * 1000, 9);
    server.cutAt = 1500 * 1000;
    server.sendsTag = false;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_ResumeKey000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QVERIFY(server.answers >= 2);
    QVERIFY(server.ifRanges.value(1).isEmpty()); // no validator, so no If-Range
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

void RemoteRelayResumeTest::aSongWithAnotherTagIsNotSpliced()
{
    // RM-RESUME: the same size, other bytes and another ETag, from a server that ignores If-Range: the
    // relay compares the resumed answer's tag with the first one's.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 3);
    server.later = noise(3 * 1000 * 1000, 4);
    server.cutAt = 1500 * 1000;
    server.honoursIfRange = false;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_ResumeKey000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QVERIFY(server.answers >= 2);
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

void RemoteRelayResumeTest::theHeldHeadIsNotSplicedToAnotherSong()
{
    // RM-PREFETCH and RM-RESUME: the head is held, then the song is replaced; the rest asked after the head
    // is another song's, and is not passed on after the held bytes.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 5);
    server.later = noise(5 * 1000 * 1000, 6);
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const Server remote { s(u"n1"), server.url(), s(u"nds_ResumeKey000000000000") };
    relay.prefetch(remote, s(u"s0"));
    QTRY_COMPARE_WITH_TIMEOUT(server.answers, 1, 5000);
    QTest::qWait(500); // the head is held
    const QString a = relay.open(remote, s(u"s0"));
    const Fetched f = fetch(a, "bytes=0-");
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

void RemoteRelayResumeTest::aBreakBeforeTheFirstByteIsResumed()
{
    // RM-RESUME: the first answer's headers come and the connection ends before any byte of its body. That
    // is a break like any other: the relay asks again (from byte 0, with a Range) and the client gets the
    // whole song, exactly.
    ChangingServer server;
    server.first = noise(2 * 1000 * 1000, 7);
    server.later = server.first;
    server.laterTag = server.firstTag;
    server.cutAt = 0;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_ResumeKey000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QCOMPARE(f.error, QNetworkReply::NoError);
    QCOMPARE(f.status, 200);
    QVERIFY(f.body == server.first);
    QCOMPARE(relay.state(a), Relay::State::Open);
    QVERIFY(server.ranges.size() >= 2);
    QCOMPARE(server.ranges.last(), QByteArray("bytes=0-"));
}

void RemoteRelayResumeTest::aSlowReaderGetsEveryByteAcrossABreak()
{
    // (planner) RM-RESUME: the relay asks again from the next byte it has passed on, not from what it had
    // read: a client that reads slowly leaves read bytes in the relay at the break (the review's F13, with
    // the probe's sizes: a 20 MB song cut at half, read at about 2 MB a second (the probe's 4 MB caught the fault
    // 2 runs in 3 here), so the relay's buffers are full when the cut comes).
    ChangingServer server;
    server.first = noise(20000000, 41);
    server.later = server.first;
    server.laterTag = server.firstTag; // the same song
    server.cutAt = 10000000;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_Any0000000000000000000") }, s(u"s1"));
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, relay.port());
    QVERIFY(client.waitForConnected(3000));
    client.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 64 * 1024);
    client.setReadBufferSize(64 * 1024); // (N5A-LOCKS) Qt's own buffer bounded too: a slow player, not a sink
    client.write("GET " + QUrl(a).path().toLatin1() + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    QByteArray got;
    QElapsedTimer clock;
    clock.start();
    // (LOAD-LOCKS) 12.3 s unloaded, paced by this loop's ticks, so it stretches with any load: a gate at load 5-7
    // ran this test 6.6 times slower (about 81 s for this row). The wait is over twice that.
    while (client.state() == QAbstractSocket::ConnectedState && clock.elapsed() < 180000) {
        QTest::qWait(10);
        got += client.read(20 * 1024); // about 2 MB a second: the relay's buffers are full at the cut
    }
    got += client.readAll();
    const qsizetype end = got.indexOf("\r\n\r\n");
    QVERIFY(end > 0);
    QVERIFY2(got.startsWith("HTTP/1.1 200"), got.left(got.indexOf("\r\n")).constData());
    const QByteArray body = got.mid(end + 4);
    QCOMPARE(body.size(), server.first.size());
    QVERIFY(body == server.first);
    QVERIFY(server.answers >= 2);
}

void RemoteRelayResumeTest::aRangeTheRelayCannotReadIsNotSentOn()
{
    // (planner) RM-RELAY: a Range that is not `bytes=A-` or `bytes=A-B` (A <= B) is not read, and never sent
    // on: the client gets the whole song with 200, and the server is asked with no Range (the review's X2).
    ChangingServer server;
    server.first = noise(200000, 42);
    server.later = server.first;
    server.laterTag = server.firstTag;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_Any0000000000000000000") }, s(u"s1"));
    for (const QByteArray &range : { QByteArray("bytes=abc-"), QByteArray("bytes=9-3"), QByteArray("items=0-5"),
             QByteArray("bytes=0-1,5-9"), QByteArray("bytes=-500") }) {
        const qsizetype before = server.ranges.size();
        const Fetched f = fetch(a, range);
        QVERIFY2(f.status == 200, range.constData());
        QVERIFY2(f.body == server.first, range.constData());
        // The fetch's first request carries no Range. (A loaded machine can add a resume after a break,
        // with the relay's own `bytes=N-`: that is RM-RESUME, not this row.)
        QVERIFY(server.ranges.size() > before);
        QVERIFY2(server.ranges.at(before).isEmpty(), server.ranges.at(before).constData());
    }
}

void RemoteRelayResumeTest::aServerThatBreaksAfterEveryHeadIsGivenUp()
{
    // (planner) RM-RESUME: a server whose every answer ends after its headers, before any byte. Headers alone
    // are not bytes flowing again: the resume time runs from the first break, and the address fails within
    // it (the review's X3). The test shortens 15 s to 1.5 s.
    ChangingServer server;
    server.first = noise(500000, 43);
    server.later = server.first;
    server.laterTag = server.firstTag;
    server.cutAt = 0;
    server.cutEvery = true;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_Any0000000000000000000") }, s(u"s1"));
    QElapsedTimer clock;
    clock.start();
    const Fetched f = fetch(a);
    QVERIFY2(clock.elapsed() < 6000, qPrintable(QString::number(clock.elapsed())));
    QVERIFY(f.body.isEmpty());
    QCOMPARE(relay.state(a), Relay::State::Failed);
    QCOMPARE(relay.failure(a), s(u"The server could not be reached."));
    QVERIFY(server.answers >= 2); // it did ask again
}

QTEST_GUILESS_MAIN(RemoteRelayResumeTest)
#include "tst_remote_relay_resume.moc"
