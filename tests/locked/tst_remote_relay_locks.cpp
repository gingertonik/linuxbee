// LOCKED ACCEPTANCE TEST (N5A-LOCKS: the N-5a round 2 review's open items). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-RESUME, as N5A-LOCKS words it). The stand-in server is
// tst_remote_relay_resume's, with two more modes: a weak If-Range that never matches (as RFC 9110 has it), and a
// first answer sent chunked, with no Content-Length (a cut shows, as the closing zero chunk never comes). Navidrome
// 0.65 sends neither a weak ETag nor an answer of unknown length for `format=raw` (its source, read by the round 2
// review); a transcode, or another server, can.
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
    bool weakNeverMatches = false; // (N5A-LOCKS) a weak If-Range never matches (RFC 9110 13.1.5): a 200
    bool firstChunked = false; // (N5A-LOCKS) the first answer is chunked, with no Content-Length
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
        const bool weakAsked = weakNeverMatches && ifRange.startsWith("W/");
        const bool partial = range.startsWith("bytes=") && !weakAsked
            && (!honoursIfRange || ifRange.isEmpty() || ifRange == tag);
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
        QByteArray body = song.mid(from, to - from + 1);
        const bool cut = (before || cutEvery) && cutAt >= 0;
        if (cut)
            body.truncate(cutAt);
        if (before && firstChunked && !partial) {
            // Chunks of 64 KiB; a cut ends inside the data, with no closing zero chunk.
            head += "Transfer-Encoding: chunked\r\n\r\n";
            QByteArray chunked;
            for (qsizetype at = 0; at < body.size(); at += 65536) {
                const QByteArray piece = body.mid(at, 65536);
                chunked += QByteArray::number(piece.size(), 16) + "\r\n" + piece + "\r\n";
            }
            if (cut)
                chunked.chop(2 + 1); // mid-chunk: the end of the last piece, and its line end, never come
            else
                chunked += "0\r\n\r\n";
            body = chunked;
        } else {
            head += "Content-Length: " + n(to - from + 1) + "\r\n\r\n";
        }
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

class RemoteRelayLocksTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aSameSizeSongWithAnotherWeakTagIsNotSpliced();
    void aHeldHeadIsNotSplicedToASameSizeSongWithAnotherWeakTag();
    void anUnchangedSongWithAWeakTagIsResumedWithoutIfRange();
    void aBreakInAnAnswerOfUnknownLengthIsNotResumed();
};

void RemoteRelayLocksTest::aSameSizeSongWithAnotherWeakTagIsNotSpliced()
{
    // RM-RESUME (N5A-LOCKS): a weak ETag is compared too. The song is replaced during a break by another of the
    // same size, whose weak tag differs (no Last-Modified, no strong tag): never spliced, the address fails.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 21);
    server.later = noise(3 * 1000 * 1000, 22);
    server.firstTag = "W/\"one\"";
    server.laterTag = "W/\"two\"";
    server.cutAt = 1500 * 1000;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_LocksKey0000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QVERIFY(server.answers >= 2); // it did ask again
    for (qsizetype i = 0; i < server.ifRanges.size(); ++i)
        QVERIFY2(server.ifRanges.at(i).isEmpty(), server.ifRanges.at(i).constData()); // a weak tag is never sent
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

void RemoteRelayLocksTest::aHeldHeadIsNotSplicedToASameSizeSongWithAnotherWeakTag()
{
    // RM-PREFETCH, RM-RESUME (N5A-LOCKS): the same after a held head.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 23);
    server.later = noise(3 * 1000 * 1000, 24);
    server.firstTag = "W/\"one\"";
    server.laterTag = "W/\"two\"";
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const Server remote { s(u"n1"), server.url(), s(u"nds_LocksKey0000000000000") };
    relay.prefetch(remote, s(u"s0"));
    QTRY_COMPARE_WITH_TIMEOUT(server.answers, 1, 5000);
    QTest::qWait(500); // the head is held
    const QString a = relay.open(remote, s(u"s0"));
    const Fetched f = fetch(a, "bytes=0-");
    QVERIFY2(notSpliced(f, server.first), qPrintable(QString::number(f.body.size())));
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

void RemoteRelayLocksTest::anUnchangedSongWithAWeakTagIsResumedWithoutIfRange()
{
    // RM-RESUME (N5A-LOCKS): a weak tag is never sent in If-Range. A server that, as RFC 9110 asks, never
    // matches a weak If-Range would answer the whole song again, and an unchanged song would fail; without it,
    // the resume is a 206 of the same song, and the client gets every byte.
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 25);
    server.later = server.first;
    server.firstTag = "W/\"one\"";
    server.laterTag = "W/\"one\"";
    server.weakNeverMatches = true;
    server.cutAt = 1500 * 1000;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_LocksKey0000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QCOMPARE(f.error, QNetworkReply::NoError);
    QVERIFY2(f.body == server.first, qPrintable(QString::number(f.body.size())));
    QVERIFY(server.answers >= 2);
    for (qsizetype i = 0; i < server.ifRanges.size(); ++i)
        QVERIFY2(server.ifRanges.at(i).isEmpty(), server.ifRanges.at(i).constData());
    QCOMPARE(relay.state(a), Relay::State::Open);
}

void RemoteRelayLocksTest::aBreakInAnAnswerOfUnknownLengthIsNotResumed()
{
    // RM-RESUME (N5A-LOCKS): the first answer is chunked, so its total is not known (a transcode's can be). A
    // break in it is not resumed, since no total can show a resume is the same song (the mutant the round 2
    // review found uncaught compared totals only when both were known): the address fails, and the client has
    // the first song's bytes only. Its answer may look whole, having no length either: the engine asks the
    // address's state at every end (RM-PLAY).
    ChangingServer server;
    server.first = noise(3 * 1000 * 1000, 26);
    server.later = noise(3 * 1000 * 1000, 27);
    server.laterTag = server.firstTag; // the same strong tag: only the length could tell them apart
    server.firstChunked = true;
    server.cutAt = 1500 * 1000;
    QVERIFY(server.listen());
    Relay relay;
    QVERIFY(relay.listen());
    relay.setResumeMs(1500);
    const QString a = relay.open({ s(u"n1"), server.url(), s(u"nds_LocksKey0000000000000") }, s(u"s0"));
    const Fetched f = fetch(a);
    QVERIFY2(f.body.size() < server.first.size(), qPrintable(QString::number(f.body.size())));
    QVERIFY(server.first.startsWith(f.body));
    QCOMPARE(relay.state(a), Relay::State::Failed);
}

QTEST_GUILESS_MAIN(RemoteRelayLocksTest)
#include "tst_remote_relay_locks.moc"
