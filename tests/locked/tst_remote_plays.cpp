// LOCKED ACCEPTANCE TEST (N-6: plays sent to Navidrome). Written by the planner, not the builder. The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the reason,
// and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAYS) and design 14, section 5.1. A real Player over a backend that
// only writes down what it is told; the test moves the clock and the backend's positions. The fake answers
// `scrobble` as Navidrome does, `ok` for any id.
#include <QDir>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <optional>

#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/plays.h"
#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QList<quint64> tokens;
    void load(const QString &) override { }
    void play() override { }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &, double, quint64 token) override { tokens.append(token); }
    bool playsRemote() const override { return true; }
    // The file is heard to its end: its length, then its position in steps to the end.
    void hearWhole(qint64 ms = 60000)
    {
        emit durationChanged(ms);
        for (qint64 at = 0; at <= ms; at += 5000)
            emit positionChanged(at);
    }
    void end() { emit ended(); }
    void join() { emit advanced(tokens.isEmpty() ? 0 : tokens.last()); }
};

quint16 aClosedPort()
{
    QTcpServer closed;
    if (!closed.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = closed.serverPort();
    closed.close();
    return port;
}

struct Rig {
    QTemporaryDir dir;
    FakeSubsonic fake;
    qint64 nowMs = 1797700000000; // the test's clock
    PlayQueue queue;
    Tape tape;
    Player player { &queue, &tape };
    std::unique_ptr<Plays> plays;

    QString remoteData() const { return dir.path() + s(u"/remote"); }
    QString db() const { return remoteData() + s(u"/n1/remote.db"); }
    Server server() const { return { s(u"n1"), fake.url(), fake.key }; }
    Server unreached() const
    {
        return { s(u"n1"), QUrl(s(u"http://127.0.0.1:%1").arg(aClosedPort())), fake.key };
    }
    QString uri(const QString &id) const { return songUri(s(u"n1"), id); }

    bool sync()
    {
        QDir().mkpath(remoteData() + s(u"/n1"));
        Catalogue catalogue;
        if (!catalogue.open(db(), s(u"n1"), nullptr))
            return false;
        Sync run(server(), &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &r) { report = r; });
        run.start();
        QElapsedTimer t;
        t.start();
        while (!report && t.elapsed() < 30000)
            QTest::qWait(10);
        return report && report->completed;
    }
    bool start(int songs = 5)
    {
        if (!fake.listen())
            return false;
        fake.fill(songs);
        if (!sync())
            return false;
        make();
        return true;
    }
    void make()
    {
        plays = std::make_unique<Plays>(remoteData(), [this] { return QDateTime::fromMSecsSinceEpoch(nowMs, QTimeZone::UTC); });
        plays->setTimeoutMs(2000);
        plays->setRetryMs(200);
        plays->watch(&player);
        plays->catalogueSynced(QStringLiteral("n1")); // (N-6 round 2) the rig synced before it made this
    }
    // The scrobbles the fake was sent: (id, time) of the submissions, or of the now-playings.
    QList<std::pair<QString, qint64>> scrobbles(bool submissions = true) const
    {
        QList<std::pair<QString, qint64>> out;
        for (const FakeSubsonic::Request &r : fake.requestsTo(s(u"scrobble"))) {
            const bool submission = r.query.queryItemValue(s(u"submission")) != QLatin1String("false");
            if (submission == submissions)
                out.append({ r.query.queryItemValue(s(u"id")), r.query.queryItemValue(s(u"time")).toLongLong() });
        }
        return out;
    }
};

using Sent = QList<std::pair<QString, qint64>>;

}

class RemotePlaysTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void onePlayIsOneSubmissionOverAJoin();
    void repeatOneCountsEachPass();
    void nowPlayingIsSentAndNeverQueued();
    void offlinePlaysAreSentInOrderWithTheirTimes();
    void aCrashAfterCountingLosesNothing();
    void aSendWithNoAnswerIsSentAgainAsItWasBeforeLaterPlays();
    void aVanishedIdIsMatchedAgainOrKept();
    void theKeyIsOnlyInThePostBody();
    void aRefusedKeyIsAskedOnce();
    void aRefusedSubmissionIsNotSentAgain();
    void aServerNotInTheSnapshotIsSentNothing();
    void aLocalPlayIsNeverSent();
};

void RemotePlaysTest::onePlayIsOneSubmissionOverAJoin()
{
    // RM-PLAYS: two remote songs joined gaplessly are two plays, each sent once, with the time it began.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s1")), r.uri(s(u"s2")) }, 0);
    QTRY_COMPARE(r.tape.tokens.size(), 1); // the next file is named
    r.nowMs += 1000;
    r.tape.hearWhole();
    r.nowMs = t0 + 60000;
    r.tape.join();
    r.tape.hearWhole();
    r.nowMs = t0 + 120000;
    r.tape.end();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 }, { s(u"s2"), t0 + 60000 } }));
    QTest::qWait(500);
    QCOMPARE(r.scrobbles().size(), 2);
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemotePlaysTest::repeatOneCountsEachPass()
{
    // RM-PLAYS, X-COUNT: under Repeat One each pass is a play; the second began when the first was counted.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.queue.setRepeat(PlayQueue::Repeat::One);
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.nowMs = t0 + 60000;
    r.tape.end();
    QTRY_COMPARE(r.scrobbles().size(), 1);
    r.tape.hearWhole();
    r.nowMs = t0 + 120000;
    r.tape.end();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 }, { s(u"s1"), t0 + 60000 } }));
}

void RemotePlaysTest::nowPlayingIsSentAndNeverQueued()
{
    // RM-PLAYS: a remote song that starts is sent as now-playing (submission=false), once; with the server not
    // reached it is dropped, never queued nor sent later.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_COMPARE(r.scrobbles(false).size(), 1);
    QCOMPARE(r.scrobbles(false).first().first, s(u"s1"));
    r.plays->setServers({ r.unreached() });
    r.queue.playNow({ r.uri(s(u"s2")) }, 0);
    QTest::qWait(300);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTest::qWait(500);
    QCOMPARE(r.scrobbles(false).size(), 1);
    QCOMPARE(r.scrobbles().size(), 0);
}

void RemotePlaysTest::offlinePlaysAreSentInOrderWithTheirTimes()
{
    // RM-PLAYS: plays counted while the server is not reached are kept, and sent, in the order heard, with the
    // times they began, once it is.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    Sent expected;
    for (const char16_t *id : { u"s3", u"s1", u"s2" }) {
        expected.append({ s(id), r.nowMs });
        r.queue.playNow({ r.uri(s(id)) }, 0);
        QTRY_COMPARE(r.player.currentPath(), r.uri(s(id)));
        r.tape.hearWhole();
        r.nowMs += 60000;
        r.tape.end();
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), expected.size());
    }
    QTest::qWait(500); // retries go on, to a closed port
    QVERIFY(r.scrobbles().isEmpty());
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), expected);
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemotePlaysTest::aCrashAfterCountingLosesNothing()
{
    // RM-PLAYS: a counted play is written before anything else is done with it; a program ended before it is
    // sent (here: the object destroyed, nothing reached) sends it at its next start, unchanged.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s4")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1); // written by the time the count is out
    r.plays.reset();
    r.make();
    const QList<PendingPlay> kept = r.plays->waiting(s(u"n1"));
    QCOMPARE(kept.size(), 1);
    QCOMPARE(kept.first().songId, s(u"s4"));
    QCOMPARE(kept.first().timeMs, t0);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s4"), t0 } }));
}

void RemotePlaysTest::aSendWithNoAnswerIsSentAgainAsItWasBeforeLaterPlays()
{
    // RM-PLAYS (the owner, 12-09): a send that went out and got no answer is sent again, unchanged (the same id
    // and time), and before any later play. It may then count twice on the server.
    Rig r;
    QVERIFY(r.start());
    r.fake.silentSubmissions = 1;
    r.plays->setServers({ r.server() });
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s1")), r.uri(s(u"s2")) }, 0);
    QTRY_COMPARE(r.tape.tokens.size(), 1);
    r.tape.hearWhole();
    r.nowMs = t0 + 60000;
    r.tape.join();
    r.tape.hearWhole();
    r.nowMs = t0 + 120000;
    r.tape.end();
    QTRY_COMPARE_WITH_TIMEOUT(r.scrobbles(),
        (Sent { { s(u"s1"), t0 }, { s(u"s1"), t0 }, { s(u"s2"), t0 + 60000 } }), 10000);
}

void RemotePlaysTest::aVanishedIdIsMatchedAgainOrKept()
{
    // RM-PLAYS, design 5.1: before a play is sent, its id is looked for in the catalogue (the server would take an
    // id it does not hold, and drop the play). s2 was given a new id (the same album, disc, track and title): its
    // play is sent with the new one. s3 is gone: its play is kept, never sent, and said.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QSignalSpy said(r.plays.get(), &Plays::notSent);
    const qint64 t0 = r.nowMs;
    for (const char16_t *id : { u"s2", u"s3" }) {
        r.queue.playNow({ r.uri(s(id)) }, 0);
        QTRY_COMPARE(r.player.currentPath(), r.uri(s(id)));
        r.tape.hearWhole();
        r.nowMs += 60000;
        r.tape.end();
    }
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 2);
    for (FakeSubsonic::Song &song : r.fake.songs)
        if (song.id == s(u"s2"))
            song.id = s(u"s2x");
    r.fake.songs.erase(std::remove_if(r.fake.songs.begin(), r.fake.songs.end(),
                           [](const FakeSubsonic::Song &song) { return song.id == QLatin1String("s3"); }),
        r.fake.songs.end());
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s2x"), t0 } }));
    QTRY_COMPARE(r.plays->keptCount(s(u"n1")), 1);
    const QList<PendingPlay> left = r.plays->waiting(s(u"n1"));
    QCOMPARE(left.size(), 1);
    QCOMPARE(left.first().songId, s(u"s3"));
    QVERIFY(left.first().kept);
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(said.last().at(0).toString(), s(u"n1"));
    QCOMPARE(said.last().at(1).toInt(), 1);
    QTest::qWait(500);
    QCOMPARE(r.scrobbles().size(), 1); // never sent, however often it is tried
    QCOMPARE(Plays::notSentWords(1), s(u"1 play could not be sent: its song is no longer on the server"));
    QCOMPARE(Plays::notSentWords(2), s(u"2 plays could not be sent: their songs are no longer on the server"));
}

void RemotePlaysTest::theKeyIsOnlyInThePostBody()
{
    // RM-SECRET: every scrobble is a POST, its key in the body, never in the request line.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.tape.end();
    QTRY_COMPARE(r.fake.requestsTo(s(u"scrobble")).size(), 2);
    for (const FakeSubsonic::Request &x : r.fake.requestsTo(s(u"scrobble"))) {
        QCOMPARE(x.method, QByteArray("POST"));
        QVERIFY(!x.urlQuery.hasQueryItem(s(u"apiKey")));
        QCOMPARE(x.query.queryItemValue(s(u"apiKey")), r.fake.key);
    }
}

void RemotePlaysTest::aRefusedKeyIsAskedOnce()
{
    // RM-AUTH: the server refuses the key (here, to the now-playing); from then on the play is kept, and the
    // server asked nothing more. (A send already on its way when the refusal comes is not this rule's: nothing
    // can heed a refusal not yet heard, so the play is counted only once the refusal has come back.)
    Rig r;
    QVERIFY(r.start());
    r.fake.authError = 44;
    r.plays->setServers({ r.server() });
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY_WITH_TIMEOUT(r.fake.requestsTo(s(u"scrobble")).size() >= 1, 5000);
    QTest::qWait(300); // the refusal has come back
    r.tape.hearWhole();
    r.tape.end();
    QTest::qWait(1000); // five retry periods
    QCOMPARE(r.fake.requestsTo(s(u"scrobble")).size(), qsizetype(1));
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
}

void RemotePlaysTest::aRefusedSubmissionIsNotSentAgain()
{
    // RM-AUTH: the refusal comes to a play's own send (no now-playing reached the server: it was not reached when
    // the song started). The play is kept, and the server asked nothing more.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.tape.end();
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.fake.requestsTo(s(u"scrobble")).isEmpty());
    r.fake.authError = 44;
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY_WITH_TIMEOUT(r.fake.requestsTo(s(u"scrobble")).size() >= 1, 5000);
    QTest::qWait(1000); // five retry periods
    QCOMPARE(r.fake.requestsTo(s(u"scrobble")).size(), qsizetype(1));
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
}

void RemotePlaysTest::aServerNotInTheSnapshotIsSentNothing()
{
    // RM-PLAY's snapshot: a server not in it (removed in Preferences) is sent nothing, not even now-playing; its
    // plays are kept.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.tape.end();
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.plays->sendWaiting();
    QTest::qWait(500);
    QVERIFY(r.fake.requestsTo(s(u"scrobble")).isEmpty());
}

void RemotePlaysTest::aLocalPlayIsNeverSent()
{
    // RM-PLAYS: linuxBee sends nothing for a local file, to Navidrome or anyone (no Last.fm of its own).
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.queue.playNow({ s(u"/music/a.flac") }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    r.tape.hearWhole();
    r.tape.end();
    QTest::qWait(500);
    QVERIFY(r.fake.requestsTo(s(u"scrobble")).isEmpty());
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

QTEST_GUILESS_MAIN(RemotePlaysTest)
#include "tst_remote_plays.moc"
