// LOCKED ACCEPTANCE TEST (N-6 round 3: a carried queue, and plays held when linuxBee closes). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAYS, round 3). The rig is tst_remote_plays_r2's.
#include <QDir>
#include <QFileInfo>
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

class RemotePlaysRound3Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aCarriedQueueIsCarriedAgainInTheSameRun();
    void donorsAreCarriedInTheOrderOfTheirNumbers();
    void aHeldPlayIsWrittenAtQuit();
    void theHeldWordsAreSaidAgainAfterASync();
    void aCountWhileTheFileIsHeldReturnsAtOnce();
};

void RemotePlaysRound3Test::aCarriedQueueIsCarriedAgainInTheSameRun()
{
    // RM-PLAYS (round 3): a queue carried to n2 knows n2's address at once, so n2 removed and the address added again
    // as n3, in the same run, carries it again, and it is sent once. n2 has no file before the carry (never synced):
    // the carry makes it, and only the carry can give it its address.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() }); // n1 known at this address
    r.plays->setServers({}); // and removed
    const qint64 t0 = r.nowMs;
    countPlay(r, r.uri(s(u"s1")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(!QFileInfo::exists(r.remoteData() + s(u"/n2/remote.db")));
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } }); // carried to n2 (not synced: nothing sent)
    QTRY_COMPARE(r.plays->waiting(s(u"n2")).size(), 1);
    r.plays->setServers({}); // n2 removed in the same run
    QVERIFY(Second::syncInto(r, r.fake, s(u"n3")));
    r.plays->setServers({ { s(u"n3"), r.fake.url(), r.fake.key } });
    r.plays->catalogueSynced(s(u"n3"));
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 } }));
    QTest::qWait(500);
    QCOMPARE(r.scrobbles().size(), 1);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(r.plays->waiting(s(u"n2")).isEmpty());
}

void RemotePlaysRound3Test::donorsAreCarriedInTheOrderOfTheirNumbers()
{
    // RM-PLAYS (round 3): two names gone at one address, n2 and n10, are carried in the order of their numbers
    // (n2 first), not of their folder names (n10 sorts before n2).
    Rig r;
    QVERIFY(r.start());
    QVERIFY(Second::syncInto(r, r.fake, s(u"n2")));
    QVERIFY(Second::syncInto(r, r.fake, s(u"n10")));
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key }, { s(u"n10"), r.fake.url(), r.fake.key } });
    const qint64 t0 = r.nowMs;
    countPlay(r, songUri(s(u"n2"), s(u"s1"))); // neither is synced in this run: both wait
    const qint64 t1 = r.nowMs;
    countPlay(r, songUri(s(u"n10"), s(u"s3")));
    QTRY_COMPARE(r.plays->waiting(s(u"n2")).size(), 1);
    QTRY_COMPARE(r.plays->waiting(s(u"n10")).size(), 1);
    QVERIFY(Second::syncInto(r, r.fake, s(u"n11")));
    r.plays->setServers({ { s(u"n11"), r.fake.url(), r.fake.key } });
    r.plays->catalogueSynced(s(u"n11"));
    r.plays->sendWaiting();
    QTRY_COMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 }, { s(u"s3"), t1 } }));
}

void RemotePlaysRound3Test::aHeldPlayIsWrittenAtQuit()
{
    // RM-PLAYS (round 3): a play held in memory (the file was held when it was counted) is written when linuxBee
    // closes, if the file takes it then; the next start finds it.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({}); // nothing is tried before the end
    const qint64 t0 = r.nowMs;
    {
        Hold hold(r.db());
        QVERIFY(hold.ok);
        countPlay(r, r.uri(s(u"s2")));
    }
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty()); // still only in memory
    r.plays.reset(); // linuxBee closes
    r.make(false);
    const QList<PendingPlay> kept = r.plays->waiting(s(u"n1"));
    QCOMPARE(kept.size(), 1);
    QCOMPARE(kept.first().songId, s(u"s2"));
    QCOMPARE(kept.first().timeMs, t0);
}

void RemotePlaysRound3Test::theHeldWordsAreSaidAgainAfterASync()
{
    // RM-PLAYS (round 3): plays held in memory are said again after each completed sync, so the words come after the
    // sync's own and are seen.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::notWritten);
    Hold hold(r.db());
    QVERIFY(hold.ok);
    countPlay(r, r.uri(s(u"s1")));
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(said.last().at(1).toInt(), 1);
    const qsizetype before = said.size();
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(said.size() > before);
    QCOMPARE(said.last().at(0).toString(), s(u"n1"));
    QCOMPARE(said.last().at(1).toInt(), 1);
}

void RemotePlaysRound3Test::aCountWhileTheFileIsHeldReturnsAtOnce()
{
    // RM-PLAYS (round 3): a write of the queue does not wait for another writer on the window's thread (the review:
    // about 4 s a count); it gives up at once and is tried again later. The play is still sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s3")) }, 0);
    QTRY_COMPARE(r.player.currentPath(), r.uri(s(u"s3")));
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.tape.hearWhole();
    r.nowMs += 60000;
    QElapsedTimer t;
    t.start();
    r.tape.end(); // the count
    QVERIFY2(t.elapsed() < 1000, qPrintable(QString::number(t.elapsed())));
    QTRY_COMPARE_WITH_TIMEOUT(r.scrobbles(), (Sent { { s(u"s3"), t0 } }), 10000);
}

QTEST_GUILESS_MAIN(RemotePlaysRound3Test)
#include "tst_remote_plays_r3.moc"
