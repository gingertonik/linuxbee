// PROPOSED LOCKED ACCEPTANCE TEST (N-6 round 2 review, rvn6r2). Written by the reviewer, not the builder.
//
// Expected values: docs/spec/remote.md (RM-PLAYS, round 2): "a play may count twice; it is never sent at every
// event"; a held play is "sent from memory after the plays of the file"; "before a play is sent its id is looked
// for in the catalogue". The rig is tst_remote_plays_r2's.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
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
    void hearWhole(qint64 ms = 60000)
    {
        emit durationChanged(ms);
        for (qint64 at = 0; at <= ms; at += 5000)
            emit positionChanged(at);
    }
    void end() { emit ended(); }
};

struct Rig {
    QTemporaryDir dir;
    FakeSubsonic fake;
    qint64 nowMs = 1797700000000;
    PlayQueue queue;
    Tape tape;
    Player player { &queue, &tape };
    std::unique_ptr<Plays> plays;

    QString remoteData() const { return dir.path() + s(u"/remote"); }
    QString db(const QString &key = QStringLiteral("n1")) const
    {
        return remoteData() + QLatin1Char('/') + key + s(u"/remote.db");
    }
    Server server() const { return { s(u"n1"), fake.url(), fake.key }; }
    QString uri(const QString &id) const { return songUri(s(u"n1"), id); }
    bool syncAs(const QString &key)
    {
        QDir().mkpath(remoteData() + QLatin1Char('/') + key);
        Catalogue catalogue;
        if (!catalogue.open(db(key), key, nullptr))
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
    bool start(int songs = 5)
    {
        if (!fake.listen())
            return false;
        fake.fill(songs);
        if (!syncAs(s(u"n1")))
            return false;
        plays = std::make_unique<Plays>(
            remoteData(), [this] { return QDateTime::fromMSecsSinceEpoch(nowMs, QTimeZone::UTC); });
        plays->setTimeoutMs(2000);
        plays->setRetryMs(200);
        plays->watch(&player);
        plays->catalogueSynced(QStringLiteral("n1"));
        return true;
    }
    QList<std::pair<QString, qint64>> scrobbles() const
    {
        QList<std::pair<QString, qint64>> out;
        for (const FakeSubsonic::Request &r : fake.requestsTo(s(u"scrobble")))
            if (r.query.queryItemValue(s(u"submission")) != QLatin1String("false"))
                out.append({ r.query.queryItemValue(s(u"id")), r.query.queryItemValue(s(u"time")).toLongLong() });
        return out;
    }
};

using Sent = QList<std::pair<QString, qint64>>;

struct Hold {
    QString name;
    bool ok = false;
    Hold(const QString &path, const QString &n)
        : name(n)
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

void countPlay(Rig &r, const QString &uri)
{
    r.queue.playNow({ uri }, 0);
    QTRY_COMPARE(r.player.currentPath(), uri);
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
}

void waitMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms)
        QTest::qWait(20);
}

}

class RemotePlaysReview2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aCarriedPlayIsSentOnceThoughItsOldQueueKeepsIt_data();
    void aCarriedPlayIsSentOnceThoughItsOldQueueKeepsIt();
    void aHeldPlayIsLookedUpBeforeItIsSent_data();
    void aHeldPlayIsLookedUpBeforeItIsSent();
    void aQueueIsNotCarriedToAnotherAddress();
};

void RemotePlaysReview2Test::aCarriedPlayIsSentOnceThoughItsOldQueueKeepsIt_data()
{
    QTest::addColumn<bool>("folder");
    QTest::newRow("its file read-only") << false;
    QTest::newRow("its folder read-only") << true;
}

void RemotePlaysReview2Test::aCarriedPlayIsSentOnceThoughItsOldQueueKeepsIt()
{
    // RM-PLAYS (round 2): n1 removed with a play waiting; its queue cannot be emptied (read-only). n2 is added at the
    // same address, and its snapshot is given again five times (each sync does): the play is sent once, not at
    // every snapshot.
    if (::geteuid() == 0)
        QSKIP("a read-only file does not stop the owner root");
    QFETCH(bool, folder);
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.plays->setServers({});
    const qint64 t0 = r.nowMs;
    countPlay(r, r.uri(s(u"s1")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.syncAs(s(u"n2")));
    const QString target = folder ? r.remoteData() + s(u"/n1") : r.db();
    QVERIFY(QFile::setPermissions(target,
        folder ? QFileDevice::ReadOwner | QFileDevice::ExeOwner : QFileDevice::Permissions(QFileDevice::ReadOwner)));
    const Server again { s(u"n2"), r.fake.url(), r.fake.key };
    for (int i = 0; i < 5; ++i) {
        r.plays->setServers({ again });
        r.plays->catalogueSynced(s(u"n2"));
        waitMs(400);
    }
    QFile::setPermissions(r.remoteData() + s(u"/n1"),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QFile::setPermissions(r.db(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    r.plays->setServers({ again }); // writable again: once more, and still once
    r.plays->catalogueSynced(s(u"n2"));
    waitMs(600);
    QCOMPARE(r.scrobbles(), (Sent { { s(u"s1"), t0 } }));
}

void RemotePlaysReview2Test::aHeldPlayIsLookedUpBeforeItIsSent_data()
{
    QTest::addColumn<bool>("gone");
    QTest::newRow("re-tagged") << false;
    QTest::newRow("gone") << true;
}

void RemotePlaysReview2Test::aHeldPlayIsLookedUpBeforeItIsSent()
{
    // RM-PLAYS: before a play is sent its id is looked for in the catalogue; a play held in memory is no exception.
    // s2 is counted while another writer holds remote.db and its first send goes unanswered. The song is then
    // re-tagged s2 -> s2x (or removed) and the catalogue synced; the writer holds the file again. At the next try
    // the play is still in memory: sent as s2x (or, its song gone, not sent).
    Rig r;
    QVERIFY(r.start());
    QFETCH(bool, gone);
    r.plays->setServers({ r.server() });
    r.plays->setRetryMs(6000);
    r.fake.silentSubmissions = 1;
    std::optional<Hold> hold;
    hold.emplace(r.db(), QStringLiteral("rv2-hold-1"));
    QVERIFY(hold->ok);
    const qint64 t0 = r.nowMs;
    countPlay(r, r.uri(s(u"s2")));
    QElapsedTimer t;
    t.start();
    while (r.scrobbles().isEmpty() && t.elapsed() < 8000)
        QTest::qWait(20);
    QCOMPARE(r.scrobbles(), (Sent { { s(u"s2"), t0 } })); // sent from memory, unanswered
    hold->release();
    if (gone)
        r.fake.songs.removeAt(2);
    else
        r.fake.songs[2].id = s(u"s2x");
    QVERIFY(r.syncAs(s(u"n1")));
    hold.emplace(r.db(), QStringLiteral("rv2-hold-2"));
    QVERIFY(hold->ok);
    waitMs(12000); // the wait, the try at the held file, the send
    hold->release();
    waitMs(1500);
    if (gone)
        QCOMPARE(r.scrobbles(), (Sent { { s(u"s2"), t0 } }));
    else
        QCOMPARE(r.scrobbles(), (Sent { { s(u"s2"), t0 }, { s(u"s2x"), t0 } }));
}

void RemotePlaysReview2Test::aQueueIsNotCarriedToAnotherAddress()
{
    // RM-PLAYS (round 2): only a server of the same address takes a removed server's queue. n1 (fake A) removed with
    // a play waiting; n2 added at fake B (another port): nothing is sent to B or A, and n1 keeps its play.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.plays->setServers({});
    countPlay(r, r.uri(s(u"s1")));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    FakeSubsonic other;
    QVERIFY(other.listen());
    other.fill(5);
    {
        QDir().mkpath(r.remoteData() + s(u"/n2"));
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.db(s(u"n2")), s(u"n2"), nullptr));
        Sync run({ s(u"n2"), other.url(), other.key }, &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &x) { report = x; });
        run.start();
        QTRY_VERIFY_WITH_TIMEOUT(report.has_value(), 30000);
        QVERIFY(report->completed);
    }
    r.plays->setServers({ { s(u"n2"), other.url(), other.key } });
    r.plays->catalogueSynced(s(u"n2"));
    r.plays->sendWaiting();
    waitMs(1000);
    QVERIFY(other.requestsTo(s(u"scrobble")).isEmpty());
    QVERIFY(r.scrobbles().isEmpty());
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.plays->waiting(s(u"n2")).isEmpty());
}

QTEST_GUILESS_MAIN(RemotePlaysReview2Test)
#include "tst_remote_plays_review2.moc"
