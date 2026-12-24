// LOCKED ACCEPTANCE TEST (N-6 round 2: no play lost, and none sent many times). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAYS, round 2). The rig is tst_remote_plays', with the review's Hold (a
// second writer holding remote.db) and a second server where a row needs one.
#include <QDir>
#include <QSqlDatabase>
#include <QSqlQuery>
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
    void make(bool synced = true)
    {
        plays = std::make_unique<Plays>(remoteData(), [this] { return QDateTime::fromMSecsSinceEpoch(nowMs, QTimeZone::UTC); });
        plays->setTimeoutMs(2000);
        plays->setRetryMs(200);
        plays->watch(&player);
        if (synced)
            plays->catalogueSynced(QStringLiteral("n1"));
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


// (review rvn6) A writer that holds remote.db (BEGIN IMMEDIATE, as a sync's transaction or a second linuxBee
// does) for as long as this lives: every write of the queue waits out its busy time and fails.
struct Hold {
    QString name = QStringLiteral("rv-review-hold");
    bool ok = false;
    explicit Hold(const QString &path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(QStringLiteral("BEGIN IMMEDIATE"));
    }
    void release()
    {
        if (name.isEmpty())
            return;
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            if (db.isOpen()) {
                QSqlQuery(db).exec(QStringLiteral("ROLLBACK"));
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(name);
        name.clear();
    }
    ~Hold() { release(); }
};


// A second server, n2, with a catalogue of its own beside n1's.
struct Second {
    FakeSubsonic fake;
    bool start(Rig &r, int songs = 5)
    {
        if (!fake.listen())
            return false;
        fake.fill(songs);
        return syncInto(r, fake);
    }
    static bool syncInto(Rig &r, const FakeSubsonic &fake, const QString &key = QStringLiteral("n2"))
    {
        QDir().mkpath(r.remoteData() + QLatin1Char('/') + key);
        Catalogue catalogue;
        if (!catalogue.open(r.remoteData() + QLatin1Char('/') + key + QStringLiteral("/remote.db"), key, nullptr))
            return false;
        Sync run({ key, fake.url(), fake.key }, &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &x) { report = x; });
        run.start();
        QElapsedTimer t;
        t.start();
        while (!report && t.elapsed() < 30000)
            QTest::qWait(10);
        return report && report->completed;
    }
};

void countPlay(Rig &r, const QString &uri)
{
    r.queue.playNow({ uri }, 0);
    QTRY_COMPARE(r.player.currentPath(), uri);
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
}

}

class RemotePlaysRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aPlayHeldInMemoryIsSaid();
    void aQueueFromAnEarlierRunWaitsForASync();
    void aReAddedServerGetsTheQueueOfItsAddress();
    void theNotSentLineIsSaidAgainAfterASync();
    void aPlayIsSentAgainOnlyAfterTheWait();
    void anImpossibleTimeIsNeverSent();
    void aPlayGoesOnlyToItsOwnServer();
    void aRematchNeverTakesOneOfSeveral();
};

void RemotePlaysRound2Test::aPlayHeldInMemoryIsSaid()
{
    // RM-PLAYS (round 2): a play the queue cannot take (another writer holds remote.db) is held in memory, and said:
    // notWritten(n1, 1). Once it is written: notWritten(n1, 0).
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    r.plays->setRetryMs(5000); // few tries at the held file: each one waits out its busy time
    QSignalSpy said(r.plays.get(), &Plays::notWritten);
    {
        Hold hold(r.db());
        QVERIFY(hold.ok);
        countPlay(r, r.uri(s(u"s1")));
        // a wall clock, not QTRY: a try at the held file blocks for its busy time, which QTRY's step count ignores
        QElapsedTimer t;
        t.start();
        while (said.isEmpty() && t.elapsed() < 15000)
            QTest::qWait(50);
        QVERIFY(!said.isEmpty());
        QCOMPARE(said.last().at(0).toString(), s(u"n1"));
        QCOMPARE(said.last().at(1).toInt(), 1);
    }
    r.plays->sendWaiting();
    QTRY_COMPARE_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).size(), 1, 15000);
    QTRY_COMPARE_WITH_TIMEOUT(said.last().at(1).toInt(), 0, 15000);
    QCOMPARE(Plays::notWrittenWords(1),
        s(u"1 play could not be saved: it is sent when the server answers, and lost if linuxBee closes first"));
    QCOMPARE(Plays::notWrittenWords(2),
        s(u"2 plays could not be saved: they are sent when the server answers, and lost if linuxBee closes first"));
}

void RemotePlaysRound2Test::aQueueFromAnEarlierRunWaitsForASync()
{
    // RM-PLAYS (round 2): a queue left by an earlier run is sent nothing until a sync of this run completes, so a
    // song whose id changed while linuxBee was closed is sent under its new id, not dropped by the server.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    const qint64 t0 = r.nowMs;
    countPlay(r, r.uri(s(u"s2")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.plays.reset(); // the program ends
    for (FakeSubsonic::Song &song : r.fake.songs)
        if (song.id == s(u"s2"))
            song.id = s(u"s2x"); // re-tagged while it was closed
    r.make(false); // the next start, before its sync
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTest::qWait(600);
    QVERIFY(r.scrobbles().isEmpty());
    QVERIFY(r.sync());
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s2x"), t0 } }));
}

void RemotePlaysRound2Test::aReAddedServerGetsTheQueueOfItsAddress()
{
    // RM-PLAYS (round 2): Remove and Add (the only way to change a key) makes a new server name; the queue left
    // under the old one is carried to the server of the same address, before its own plays, and sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() }); // n1 was known at this address
    r.plays->setServers({}); // and removed: its play waits, and nothing is sent anywhere
    const qint64 t0 = r.nowMs;
    countPlay(r, r.uri(s(u"s1")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QTest::qWait(300);
    QVERIFY(r.fake.requestsTo(s(u"scrobble")).isEmpty());
    QVERIFY(Second::syncInto(r, r.fake, s(u"n2"))); // added again: n2, at the same address
    const Server again { s(u"n2"), r.fake.url(), r.fake.key };
    r.plays->setServers({ again });
    r.plays->catalogueSynced(s(u"n2"));
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 } }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QTRY_VERIFY(r.plays->waiting(s(u"n2")).isEmpty());
}

void RemotePlaysRound2Test::theNotSentLineIsSaidAgainAfterASync()
{
    // RM-PLAYS (round 2): plays kept (their songs gone) are said again after each completed sync, so the words come
    // after the sync's own line and are seen.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    countPlay(r, r.uri(s(u"s3")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.fake.songs.removeAt(3); // s3 gone
    QVERIFY(r.sync());
    QSignalSpy said(r.plays.get(), &Plays::notSent);
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(said.last().at(1).toInt(), 1);
    const qsizetype before = said.size();
    QVERIFY(r.sync());
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(said.size() > before);
    QCOMPARE(said.last().at(1).toInt(), 1);
}

void RemotePlaysRound2Test::aPlayIsSentAgainOnlyAfterTheWait()
{
    // RM-PLAYS (round 2): after a send with no answer, that server is sent nothing until the wait is over, however
    // many plays are counted or sends asked for meanwhile (the review: 40 sends of one play in a 2-minute outage).
    Rig r;
    QVERIFY(r.start());
    r.plays->setRetryMs(5000);
    r.fake.silentSubmissions = 100; // every submission goes unanswered
    r.plays->setServers({ r.server() });
    countPlay(r, r.uri(s(u"s1")));
    QTRY_COMPARE(r.scrobbles().size(), 1);
    QElapsedTimer t;
    t.start();
    QTest::qWait(300); // the send's end (no answer) has come back: the wait has begun
    for (const char16_t *id : { u"s2", u"s3", u"s4" }) {
        countPlay(r, r.uri(s(id)));
        r.plays->sendWaiting();
        r.plays->catalogueSynced(s(u"n1"));
        QTest::qWait(100); // each event is acted on
    }
    QVERIFY2(t.elapsed() < 4000, qPrintable(QString::number(t.elapsed()))); // still inside the wait
    QCOMPARE(r.scrobbles().size(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(r.scrobbles().size(), 2, 15000); // the wait over: the same play again
    QCOMPARE(r.scrobbles().at(1), r.scrobbles().at(0));
}

void RemotePlaysRound2Test::anImpossibleTimeIsNeverSent()
{
    // RM-PLAYS (round 2): a play whose time is 0 or less (or more than a day ahead) is kept and never sent; it is
    // not among the plays whose songs are gone, and the plays after it are sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    const qint64 good = r.nowMs;
    r.nowMs = -5; // a clock that is wrong when the song starts
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_COMPARE(r.player.currentPath(), r.uri(s(u"s1")));
    r.nowMs = good;
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
    const qint64 t1 = r.nowMs;
    countPlay(r, r.uri(s(u"s2")));
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s2"), t1 } }));
    QTest::qWait(500);
    QCOMPARE(r.scrobbles().size(), 1);
    const QList<PendingPlay> left = r.plays->waiting(s(u"n1"));
    QCOMPARE(left.size(), 1);
    QCOMPARE(left.first().timeMs, qint64(-5));
    QVERIFY(left.first().kept);
    QCOMPARE(r.plays->keptCount(s(u"n1")), 0);
}

void RemotePlaysRound2Test::aPlayGoesOnlyToItsOwnServer()
{
    // RM-PLAYS: two servers: each play is sent to its own, and only there.
    Rig r;
    QVERIFY(r.start());
    Second two;
    QVERIFY(two.start(r));
    r.plays->setServers({ r.server(), { s(u"n2"), two.fake.url(), two.fake.key } });
    r.plays->catalogueSynced(s(u"n2"));
    countPlay(r, r.uri(s(u"s1")));
    countPlay(r, songUri(s(u"n2"), s(u"s4")));
    QTRY_COMPARE(r.scrobbles().size(), 1);
    QTRY_COMPARE(two.fake.requestsTo(s(u"scrobble")).size(), 2); // its now-playing and its play
    QCOMPARE(r.scrobbles().first().first, s(u"s1"));
    for (const FakeSubsonic::Request &x : two.fake.requestsTo(s(u"scrobble")))
        QCOMPARE(x.query.queryItemValue(s(u"id")), s(u"s4"));
    QCOMPARE(r.fake.requestsTo(s(u"scrobble")).size(), 2); // n1's own now-playing and play
}

void RemotePlaysRound2Test::aRematchNeverTakesOneOfSeveral()
{
    // RM-PLAYS: a vanished id is matched again only when exactly one song fits. s2 is gone, and two songs now have
    // its album, disc, track and title (both keys fit twice): the play is kept, and nothing is sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    countPlay(r, r.uri(s(u"s2")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    FakeSubsonic::Song one = r.fake.songs.at(2);
    r.fake.songs.removeAt(2);
    one.id = s(u"s2a");
    r.fake.songs.append(one);
    one.id = s(u"s2b");
    r.fake.songs.append(one);
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    r.plays->sendWaiting();
    QTRY_COMPARE(r.plays->keptCount(s(u"n1")), 1);
    QTest::qWait(500);
    QVERIFY(r.scrobbles().isEmpty());
}

QTEST_GUILESS_MAIN(RemotePlaysRound2Test)
#include "tst_remote_plays_r2.moc"
