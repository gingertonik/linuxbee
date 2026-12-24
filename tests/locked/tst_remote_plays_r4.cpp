// LOCKED ACCEPTANCE TEST (N-6 round 4: a play the server confirmed is not sent again). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAYS, round 4). The rig is tst_remote_plays_r3's. In every row about a
// confirmed play, the play is in the file BEFORE the file stops taking writes (the orchestrator's probe of round 3:
// 23 sends of one play in 500 ms).
#include <QDir>
#include <QFile>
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

#include <unistd.h>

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

class RemotePlaysRound4Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aConfirmedPlayIsSentOnceWhileTheFileIsHeld();
    void aConfirmedPlayIsSentOnceInAReadOnlyFolder();
    void aConfirmedPlayIsTakenOutAtQuit();
    void aConfirmedPlayIsNotCarried();
    void aNameUsedAgainTakesItsQueueBack();
    void aQueuePassedBackAndForthIsNotLost();
};

namespace {

// Two plays in n1's file, none sent: no sync of this run yet.
Sent queueTwo(Rig &r)
{
    r.make(false);
    r.plays->setServers({ r.server() });
    Sent expected;
    for (const char16_t *id : { u"s1", u"s2" }) {
        expected.append({ s(id), r.nowMs });
        countPlay(r, r.uri(s(id)));
    }
    return expected;
}

// A folder that takes no write for as long as this lives.
struct ReadOnly {
    QString path;
    explicit ReadOnly(const QString &p)
        : path(p)
    {
        QFile::setPermissions(path, QFile::ReadOwner | QFile::ExeOwner);
    }
    void release()
    {
        if (!path.isEmpty())
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        path.clear();
    }
    ~ReadOnly() { release(); }
};

// What the next start finds in n1's queue.
QList<PendingPlay> nextStart(Rig &r)
{
    r.plays.reset();
    r.make(false);
    return r.plays->waiting(s(u"n1"));
}

}

void RemotePlaysRound4Test::aConfirmedPlayIsSentOnceWhileTheFileIsHeld()
{
    // RM-PLAYS (round 4): the server confirms a play whose row cannot be taken out (another writer holds the file):
    // it is not sent again, it is not waiting, and the play after it goes. The row goes at the next try.
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 2);
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.scrobbles().size() >= 2);
    QTest::qWait(500);
    QCOMPARE(r.scrobbles(), expected);
    r.plays->sendWaiting();
    r.plays->catalogueSynced(s(u"n1"));
    QTest::qWait(300);
    QCOMPARE(r.scrobbles(), expected);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    hold.release();
    r.plays->sendWaiting(); // the next try takes the rows out
    {
        // looked for in the file itself: waiting() would not list them either way
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"look"));
        db.setDatabaseName(r.db());
        QVERIFY(db.open());
        QSqlQuery q(db);
        QVERIFY(q.exec(s(u"SELECT count(*) FROM pending")) && q.next());
        QCOMPARE(q.value(0).toInt(), 0);
        q.finish();
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"look"));
    QCOMPARE(r.scrobbles(), expected);
}

void RemotePlaysRound4Test::aConfirmedPlayIsSentOnceInAReadOnlyFolder()
{
    // RM-PLAYS (round 4): the same where nothing but closing ended it: a server folder that takes no write.
    if (::geteuid() == 0)
        QSKIP("a read-only folder does not stop root");
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    ReadOnly folder(r.remoteData() + s(u"/n1"));
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.scrobbles().size() >= 2);
    QTest::qWait(500);
    QCOMPARE(r.scrobbles(), expected);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    folder.release();
    r.plays->sendWaiting();
    QVERIFY(nextStart(r).isEmpty());
    QCOMPARE(r.scrobbles(), expected);
}

void RemotePlaysRound4Test::aConfirmedPlayIsTakenOutAtQuit()
{
    // RM-PLAYS (round 4): nothing is tried between the confirmation and the close: the close takes the rows out, so
    // the next start does not send them again.
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    {
        Hold hold(r.db());
        QVERIFY(hold.ok);
        r.plays->catalogueSynced(s(u"n1"));
        QTRY_VERIFY(r.scrobbles().size() >= 2);
        QTest::qWait(300);
    }
    QCOMPARE(r.scrobbles(), expected);
    QVERIFY(nextStart(r).isEmpty());
}

void RemotePlaysRound4Test::aConfirmedPlayIsNotCarried()
{
    // RM-PLAYS (round 4): n1's plays were confirmed and could not be taken out; n1 is removed and its address added
    // again as n2, in the same run: they are not carried as plays that wait.
    if (::geteuid() == 0)
        QSKIP("a read-only folder does not stop root");
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    ReadOnly folder(r.remoteData() + s(u"/n1"));
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.scrobbles().size() >= 2);
    QTest::qWait(300);
    QCOMPARE(r.scrobbles(), expected);
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } });
    QVERIFY(r.plays->waiting(s(u"n2")).isEmpty());
    r.plays->catalogueSynced(s(u"n2"));
    r.plays->sendWaiting();
    QTest::qWait(500);
    QCOMPARE(r.scrobbles(), expected);
}

void RemotePlaysRound4Test::aNameUsedAgainTakesItsQueueBack()
{
    // RM-PLAYS (round 4): n1's queue was carried to n2; the name n1 is used again at the address (the settings
    // begun anew, the data folder kept): n2's queue is carried to n1, though n2 has a record that names n1.
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } });
    QCOMPARE(r.plays->waiting(s(u"n2")).size(), 2);
    r.plays->setServers({ r.server() });
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 2);
    QCOMPARE(r.plays->waiting(s(u"n2")).size(), 0);
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_COMPARE(r.scrobbles(), expected);
    QTest::qWait(300);
    QCOMPARE(r.scrobbles(), expected);
}

void RemotePlaysRound4Test::aQueuePassedBackAndForthIsNotLost()
{
    // RM-PLAYS (round 4): and carried to n2 once more: what n2 recorded of n1 the first time was let go of with the
    // plays it handed back, so these are not taken for plays it has had.
    Rig r;
    QVERIFY(r.start());
    const Sent expected = queueTwo(r);
    const Server two { s(u"n2"), r.fake.url(), r.fake.key };
    r.plays->setServers({ two });
    r.plays->setServers({ r.server() });
    r.plays->setServers({ two });
    QCOMPARE(r.plays->waiting(s(u"n2")).size(), 2);
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 0);
    r.plays->catalogueSynced(s(u"n2"));
    QTRY_COMPARE(r.scrobbles(), expected);
    QTest::qWait(300);
    QCOMPARE(r.scrobbles(), expected);
}

QTEST_GUILESS_MAIN(RemotePlaysRound4Test)
#include "tst_remote_plays_r4.moc"
