// LOCKED ACCEPTANCE TEST (BUSY-LOOK round 2: a file that cannot be read stops no play for good, and loses none it need not).
// Written by the planner, not the builder; the first row is the reviewer's. The builder makes these pass by changing src/, never
// by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LOOK, RM-PLAYS). Every request goes to the fake.
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimeZone>
#include <QtTest>

#include <dlfcn.h>
#include <functional>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

#include <unistd.h>

#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/plays.h"
#include "remote/remote.h"
#include "support/fakesubsonic.h"

#pragma GCC diagnostic ignored "-Wunused-function" // the rig is shared, and not all of it is used here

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
    std::function<void(FakeSubsonic &)> before; // what the server holds at the first sync
    qsizetype mark = 0; // (N-8a) the requests before a row's own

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
        // (N-8a) an owned list, and a read-only one
        FakeSubsonic::Playlist mix;
        mix.id = QStringLiteral("pl1");
        mix.name = QStringLiteral("Mix");
        mix.songIds = { QStringLiteral("s1"), QStringLiteral("s2"), QStringLiteral("s3") };
        fake.playlists.append(mix);
        FakeSubsonic::Playlist smart;
        smart.id = QStringLiteral("pl2");
        smart.name = QStringLiteral("Smart");
        smart.readonly = true;
        smart.songIds = { QStringLiteral("s4") };
        fake.playlists.append(smart);
        if (before)
            before(fake);
        if (!sync())
            return false;
        make();
        mark = fake.requests.size(); // (N-8a) what the rig's own sync asked (getPlaylist among it) is not a row's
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

// What the fake was sent, in order (now-playings left out): "scrobble s1", "setRating s2 4", "getPlaylist pl1",
// "createPlaylist pl1 Mix s1,s2", "createPlaylist - Copy s1,s3", "deletePlaylist pl1".
QStringList sentLog(const Rig &r)
{
    QStringList out;
    for (qsizetype i = r.mark; i < r.fake.requests.size(); ++i) {
        const FakeSubsonic::Request &x = r.fake.requests.at(i);
        const QString id = x.query.queryItemValue(s(u"id"));
        if (x.endpoint == QLatin1String("scrobble") && x.query.queryItemValue(s(u"submission")) != QLatin1String("false"))
            out.append(s(u"scrobble ") + id);
        else if (x.endpoint == QLatin1String("setRating"))
            out.append(s(u"setRating ") + id + u' ' + x.query.queryItemValue(s(u"rating")));
        else if (x.endpoint == QLatin1String("getPlaylist") || x.endpoint == QLatin1String("deletePlaylist"))
            out.append(x.endpoint + u' ' + id);
        else if (x.endpoint == QLatin1String("createPlaylist")) {
            const QString list = x.query.queryItemValue(s(u"playlistId"));
            out.append(s(u"createPlaylist ") + (list.isEmpty() ? s(u"-") : list) + u' '
                + x.query.queryItemValue(s(u"name")) + u' ' + x.query.allQueryItemValues(s(u"songId")).join(u','));
        }
    }
    return out;
}

void countPlay(Rig &r, const QString &id)
{
    r.queue.playNow({ r.uri(id) }, 0);
    QTRY_COMPARE(r.player.currentPath(), r.uri(id));
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
}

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

// Runs statements on a file through a connection of its own; the first error, or nothing.
QString runSql(const QString &path, const QStringList &statements)
{
    QString error;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"by-hand"));
        db.setDatabaseName(path);
        if (!db.open())
            error = s(u"not opened");
        for (const QString &sql : statements) {
            QSqlQuery q(db);
            if (error.isEmpty() && !q.exec(sql))
                error = sql + s(u": ") + q.lastError().text();
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"by-hand"));
    return error;
}

// Every row of a query, its values joined by "|".
QStringList look(const QString &path, const QString &sql)
{
    QStringList out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"look"));
        db.setDatabaseName(path);
        db.setConnectOptions(s(u"QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            QSqlQuery q(db);
            if (!q.exec(sql))
                out.append(s(u"error: ") + q.lastError().text());
            while (q.next()) {
                QStringList row;
                for (int i = 0; i < q.record().count(); ++i)
                    row.append(q.value(i).isNull() ? s(u"NULL") : q.value(i).toString());
                out.append(row.join(u'|'));
            }
            q.finish();
        } else {
            out.append(s(u"error: not opened"));
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"look"));
    return out;
}

// n1's remote.db as an older linuxBee wrote it: schema 1, five songs as the fake's first sync gave them, and a queue.
// changes: the queue as N-7a wrote it (kind 0 a play, 1 a rating, 2 Love); otherwise as N-6 did (plays only).
QString makeOld(Rig &r, bool changes)
{
    QStringList sql {
        s(u"CREATE TABLE songs (id TEXT PRIMARY KEY, title TEXT, artist TEXT, album TEXT, albumId TEXT, albumArtist "
          u"TEXT, genre TEXT, suffix TEXT, track INTEGER, disc INTEGER, year INTEGER, duration INTEGER, bitRate INTEGER, "
          u"samplingRate INTEGER, channelCount INTEGER, rating INTEGER, playCount INTEGER, starred INTEGER, size INTEGER)"),
        s(u"CREATE TABLE albums (id TEXT PRIMARY KEY, name TEXT, artist TEXT, year INTEGER, songCount INTEGER)"),
        s(u"CREATE TABLE playlists (id TEXT PRIMARY KEY, name TEXT, owner TEXT, changed TEXT, readonly INTEGER)"),
        s(u"CREATE TABLE playlist_songs (playlistId TEXT, position INTEGER, songId TEXT, PRIMARY KEY (playlistId, "
          u"position))"),
        s(u"CREATE TABLE queue_for (address TEXT NOT NULL)"),
        s(u"CREATE TABLE carried (donor TEXT PRIMARY KEY, last INTEGER NOT NULL)"),
        s(u"CREATE TABLE pending (seq INTEGER PRIMARY KEY AUTOINCREMENT, songId TEXT NOT NULL, timeMs INTEGER NOT NULL, "
          u"albumId TEXT, album TEXT, albumArtist TEXT, disc INTEGER, track INTEGER, title TEXT, kept INTEGER NOT NULL "
          u"DEFAULT 0")
            + (changes ? s(u", kind INTEGER NOT NULL DEFAULT 0, value INTEGER NOT NULL DEFAULT 0)") : s(u")")),
        s(u"INSERT INTO playlists VALUES ('pl1', 'Mix', 'me', 'old', 0)"),
        s(u"INSERT INTO playlist_songs VALUES ('pl1', 0, 's1')"),
        s(u"INSERT INTO carried VALUES ('n7', 12)"),
        s(u"PRAGMA user_version = 1"),
    };
    for (int i = 0; i < 5; ++i)
        sql.append(s(u"INSERT INTO songs (id, title, album, albumId, albumArtist, track, disc) VALUES ('s%1', 'Old %1', "
                     u"'Album 0', 'a0', 'Someone', %2, 1)")
                       .arg(i)
                       .arg(i + 1));
    const QString row = s(u"INSERT INTO pending (songId, timeMs, albumId, album, albumArtist, disc, track, title, kept) "
                          u"VALUES ('%1', %2, 'a0', 'Album 0', 'Someone', 1, %3, 'Old', %4)");
    sql.append(row.arg(s(u"s1")).arg(r.nowMs - 900000).arg(2).arg(0));
    sql.append(row.arg(s(u"gone")).arg(r.nowMs - 800000).arg(99).arg(1)); // kept: its song was not on the server
    sql.append(row.arg(s(u"s2")).arg(r.nowMs - 700000).arg(3).arg(0));
    if (changes) {
        const QString change = s(u"INSERT INTO pending (songId, timeMs, kind, value) VALUES ('%1', %2, %3, %4)");
        sql.append(change.arg(s(u"s3")).arg(r.nowMs - 600000).arg(1).arg(4));
        sql.append(change.arg(s(u"s4")).arg(r.nowMs - 500000).arg(2).arg(1));
    }
    QDir().mkpath(r.remoteData() + s(u"/n1"));
    return runSql(r.db(), sql);
}

// A file this linuxBee wrote, made what the one before would have written: no mbid, schema 1. A file with no such
// column is left as it is.
QString takeMbidOut(const QString &path)
{
    QStringList sql;
    for (const QString &name : look(path, s(u"SELECT name FROM sqlite_master WHERE type = 'index' AND sql LIKE '%mbid%'")))
        sql.append(s(u"DROP INDEX ") + name);
    for (const char16_t *table : { u"songs", u"pending" })
        if (look(path, s(u"SELECT name FROM pragma_table_info('%1') WHERE name = 'mbid'").arg(s(table))).size() == 1)
            sql.append(s(u"ALTER TABLE %1 DROP COLUMN mbid").arg(s(table)));
    sql.append(s(u"PRAGMA user_version = 1"));
    return runSql(path, sql);
}

const QString kOldQueue = QStringLiteral("SELECT seq, songId, timeMs, albumId, album, albumArtist, disc, track, title, kept "
                                         "FROM pending ORDER BY seq");

// The fake, and Plays, on a remote.db that is there already (Rig::start would sync first).
bool startOn(Rig &r)
{
    if (!r.fake.listen())
        return false;
    r.fake.fill(5);
    return true;
}

void makePlays(Rig &r)
{
    r.plays = std::make_unique<Plays>(
        r.remoteData(), [&r] { return QDateTime::fromMSecsSinceEpoch(r.nowMs, QTimeZone::UTC); });
    r.plays->setTimeoutMs(2000);
    r.plays->setRetryMs(200);
    r.plays->watch(&r.player);
}

QStringList waitingIds(Rig &r, const QString &key)
{
    QStringList ids;
    for (const PendingPlay &p : r.plays->waiting(key))
        ids.append(p.songId);
    return ids;
}

FakeSubsonic::Song *songOf(Rig &r, const QString &id)
{
    for (FakeSubsonic::Song &song : r.fake.songs)
        if (song.id == id)
            return &song;
    return nullptr;
}

const QString kOne = QStringLiteral("189002e7-3285-4e2e-92a3-7f6c30d407a2");

}

namespace {

const QString kTwo = QStringLiteral("5b11f4ce-a62d-471e-81fc-a69a8278c7da");

// Every look into the songs that uses this column fails; the others answer. (`songs` becomes a view with a column whose
// value cannot be worked out.) No second program and no timing is needed for it.
bool breakLooksBy(Rig &r, const QString &column)
{
    const QStringList columns = look(r.db(), s(u"SELECT name FROM pragma_table_info('songs')"));
    QStringList list;
    for (const QString &each : columns)
        list.append(each == column ? s(u"abs(-9223372036854775807 - 1) AS \"%1\"").arg(each) : s(u"\"%1\"").arg(each));
    return columns.contains(column)
        && runSql(r.db(), { s(u"ALTER TABLE songs RENAME TO songs_real"), s(u"CREATE VIEW songs AS SELECT %1 FROM songs_real").arg(list.join(u',')) }).isEmpty();
}

bool mendLooks(Rig &r)
{
    return runSql(r.db(), { s(u"DROP VIEW songs"), s(u"ALTER TABLE songs_real RENAME TO songs") }).isEmpty();
}

// Another program has the file for itself: nothing can be read.
struct Exclusive {
    QString name = QStringLiteral("look-exclusive");
    bool ok = false;
    explicit Exclusive(const QString &path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(QStringLiteral("BEGIN EXCLUSIVE"));
    }
    ~Exclusive()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            QSqlQuery(db).exec(QStringLiteral("ROLLBACK"));
            db.close();
        }
        QSqlDatabase::removeDatabase(name);
    }
};

// SQLite asks this before every table, column and PRAGMA a statement uses, on every connection of the process; true
// refuses it, and the statement fails. Set only while a row needs it.
constexpr int kPragma = 19, kRead = 20; // SQLITE_PRAGMA (its name, its argument), SQLITE_READ (table, column)
constexpr int kSelect = 21; // SQLITE_SELECT: once a SELECT, those inside others too
std::function<bool(int action, const QByteArray &a, const QByteArray &b)> refuse;

quintptr asking = 0; // which connection asks, counted from the first one opened

int authorize(void *which, int action, const char *a, const char *b, const char *, const char *)
{
    asking = reinterpret_cast<quintptr>(which);
    return refuse && refuse(action, a, b) ? 1 : 0; // SQLITE_DENY
}

quintptr opened = 0;

int onOpen(void *db, const char **, const void *)
{
    using Set = int (*)(void *, int (*)(void *, int, const char *, const char *, const char *, const char *), void *);
    if (const auto set = reinterpret_cast<Set>(dlsym(dlopen("libsqlite3.so.0", RTLD_NOW), "sqlite3_set_authorizer")))
        set(db, authorize, reinterpret_cast<void *>(++opened));
    return 0;
}

bool askBeforeEveryStatement()
{
    using Auto = int (*)(void (*)());
    void *lib = dlopen("libsqlite3.so.0", RTLD_NOW);
    const auto add = lib ? reinterpret_cast<Auto>(dlsym(lib, "sqlite3_auto_extension")) : nullptr;
    return add && add(reinterpret_cast<void (*)()>(onOpen)) == 0;
}

// The song played as s1 is on the server as `real`, by its recording only; the album's keys fit `decoy`.
void moveAndDecoy(Rig &r)
{
    FakeSubsonic::Song other = r.fake.songs.at(1);
    other.id = s(u"decoy");
    other.mbid.clear();
    r.fake.songs[1].id = s(u"real");
    r.fake.songs[1].albumId = s(u"other");
    r.fake.songs.append(other);
}

void go(Rig &r)
{
    r.mark = r.fake.requests.size();
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
}

}

namespace {

int asked(const Rig &r, const QString &endpoint, const QString &id = {})
{
    int n = 0;
    for (qsizetype i = r.mark; i < r.fake.requests.size(); ++i) {
        const FakeSubsonic::Request &x = r.fake.requests.at(i);
        n += x.endpoint == endpoint && (id.isEmpty() || x.query.queryItemValue(s(u"id")) == id) ? 1 : 0;
    }
    return n;
}

// A file or a folder nobody may read or enter, until this goes.
struct Shut {
    QString path;
    QFile::Permissions was;
    bool ok = false;
    explicit Shut(const QString &p)
        : path(p)
        , was(QFile::permissions(p))
    {
        ok = QFile::setPermissions(p, {});
    }
    ~Shut() { QFile::setPermissions(path, was); }
};

}

class RemoteLookRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aFileLockedInStepWithTheWaitIsReadAllTheSame()
    {
        // The reviewer's row. Another program locks the file for 80 ms around each full second of the clock timers run by, and
        // leaves it free for the other 920. The first look meets a lock; one of the next ones must not.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        r.plays->setRetryMs(1000);
        using namespace std::chrono;
        std::atomic<bool> stop { false }, held { false };
        std::thread other([path = r.db(), &stop, &held] {
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"in-step"));
                db.setDatabaseName(path);
                db.open();
                QSqlQuery q(db);
                while (!stop) {
                    const auto now = steady_clock::now();
                    const auto full = time_point_cast<seconds>(now + milliseconds(40)) + seconds(1);
                    std::this_thread::sleep_until(full - milliseconds(40));
                    held = q.exec(s(u"BEGIN EXCLUSIVE"));
                    std::this_thread::sleep_until(full + milliseconds(40));
                    held = false;
                    q.exec(s(u"ROLLBACK"));
                }
                db.close();
            }
            QSqlDatabase::removeDatabase(s(u"in-step"));
        });
        const auto end = qScopeGuard([&] {
            stop = true;
            other.join();
        });
        QElapsedTimer t;
        t.start();
        while (!held && t.elapsed() < 5000)
            QThread::usleep(200);
        go(r); // the first look, while it is held
        QCOMPARE(sentLog(r), QStringList());
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), QStringList { s(u"scrobble s1") }, 12000);
    }

    void aFolderThatIsShutIsNotNoFile()
    {
        // The older play is in the file, which cannot be asked for: the newer one does not go before it.
        if (::geteuid() == 0)
            QSKIP("the superuser can enter every folder");
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
        {
            const Shut shut(QFileInfo(r.db()).path());
            QVERIFY(shut.ok);
            countPlay(r, s(u"s2"));
            go(r);
            QTest::qWait(500);
            QCOMPARE(sentLog(r), QStringList());
            QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
        }
        QTRY_COMPARE(sentLog(r), (QStringList { s(u"scrobble s1"), s(u"scrobble s2") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    }

    void aConfirmedPlayIsNotForgottenWhenTheFolderIsShut()
    {
        // The server has the play, and its row could not be taken out. The folder is shut and opened: it is not sent again.
        if (::geteuid() == 0)
            QSKIP("the superuser can enter every folder");
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QCOMPARE(runSql(r.db(), { s(u"CREATE TRIGGER no_out BEFORE DELETE ON pending BEGIN SELECT RAISE(ABORT, 'no'); END") }), QString());
        QSignalSpy sent(r.plays.get(), &Plays::sent);
        go(r);
        QTRY_COMPARE(sent.size(), 1);
        QCOMPARE(look(r.db(), s(u"SELECT songId FROM pending")), QStringList { s(u"s1") });
        {
            const Shut shut(QFileInfo(r.db()).path());
            QVERIFY(shut.ok);
            r.plays->sendWaiting();
            QTest::qWait(300);
        }
        r.plays->sendWaiting();
        QTest::qWait(500);
        QCOMPARE(sentLog(r), QStringList { s(u"scrobble s1") });
        QCOMPARE(runSql(r.db(), { s(u"DROP TRIGGER no_out") }), QString());
        r.plays->sendWaiting();
        QTRY_COMPARE(look(r.db(), s(u"SELECT songId FROM pending")), QStringList());
        QCOMPARE(sentLog(r), QStringList { s(u"scrobble s1") });
    }

    void aHeldPlayIsSentByItsOwnId_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("another program has the file for itself") << 0;
        QTest::newRow("the file may not be read") << 1;
        QTest::newRow("the folder may not be entered") << 2;
        QTest::newRow("the file is damaged") << 3;
    }
    void aHeldPlayIsSentByItsOwnId()
    {
        // The file cannot be read, and may not be in this run. After five waits the plays held in memory go by their own ids,
        // each asked for first. The one in the file goes when the file can be read; none twice.
        QFETCH(int, how);
        if ((how == 1 || how == 2) && ::geteuid() == 0)
            QSKIP("the superuser can read every file");
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
        std::unique_ptr<Exclusive> lock;
        std::unique_ptr<Shut> shut;
        if (how == 0) {
            lock = std::make_unique<Exclusive>(r.db());
            QVERIFY(lock->ok);
        } else if (how == 3) {
            QFile f(r.db());
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(QByteArray(40000, 'x')), qint64(40000));
        } else {
            shut = std::make_unique<Shut>(how == 1 ? r.db() : QFileInfo(r.db()).path());
            QVERIFY(shut->ok);
        }
        QSignalSpy held(r.plays.get(), &Plays::notWritten);
        QSignalSpy sent(r.plays.get(), &Plays::sent);
        countPlay(r, s(u"s2"));
        countPlay(r, s(u"s3"));
        QCOMPARE(held.last().at(1).toInt(), 2);
        // only plays are ever held: these are refused at the call
        QVERIFY(!r.plays->setRating(r.uri(s(u"s2")), 4));
        QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
        QCOMPARE(held.last().at(1).toInt(), 2);
        QElapsedTimer t;
        t.start();
        go(r);
        const QStringList both { s(u"scrobble s2"), s(u"scrobble s3") };
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), both, 15000);
        QVERIFY2(t.elapsed() >= 450, qPrintable(QString::number(t.elapsed())));
        QTRY_COMPARE(sent.size(), 2);
        QCOMPARE(held.last().at(1).toInt(), 0);
        QTest::qWait(400);
        QCOMPARE(sentLog(r), both);
        QCOMPARE(asked(r, s(u"getSong")), 2);
        if (how == 3)
            return; // what was in the file is not to be had
        lock.reset();
        shut.reset();
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), both + QStringList { s(u"scrobble s1") }, 10000);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(300);
        QCOMPARE(sentLog(r).size(), 3);
    }

    void aHeldPlayWhoseIdIsGoneStaysHeld()
    {
        // Navidrome answers ok to a play of an id it does not have, and drops it. So it is asked first: that play stays held,
        // the next one goes, and with the file back its song is found under its new id.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        QSignalSpy held(r.plays.get(), &Plays::notWritten);
        {
            const Hold hold(r.db()); // it can be read, so the plays have their keys, and not written to
            QVERIFY(hold.ok);
            countPlay(r, s(u"s1"));
            countPlay(r, s(u"s3"));
        }
        QCOMPARE(held.last().at(1).toInt(), 2);
        r.fake.songs[1].id = s(u"real");
        {
            const Exclusive lock(r.db());
            QVERIFY(lock.ok);
            go(r);
            QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), QStringList { s(u"scrobble s3") }, 15000);
            QTRY_COMPARE(held.last().at(1).toInt(), 1);
            QTest::qWait(500);
            QCOMPARE(sentLog(r), QStringList { s(u"scrobble s3") });
            QCOMPARE(asked(r, s(u"getSong"), s(u"s1")), 1); // and is not asked for at every try
            r.plays->setServers({});
        }
        QVERIFY(r.sync());
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble real") });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(held.last().at(1).toInt(), 0);
    }

    void withNoAnswerTheIdIsAskedForAgain_data()
    {
        QTest::addColumn<int>("what");
        QTest::newRow("the connection is cut") << -1;
        QTest::newRow("a gateway's 502") << -502;
        QTest::newRow("another error of the server's") << 9999;
        QTest::newRow("the key is refused") << 44;
    }
    void withNoAnswerTheIdIsAskedForAgain()
    {
        QFETCH(int, what);
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        const Exclusive lock(r.db());
        QVERIFY(lock.ok);
        countPlay(r, s(u"s2"));
        int times = 0;
        r.fake.pre = [&times, what](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("getSong") && ++times == 1 ? what : 0; };
        go(r);
        QTRY_COMPARE_WITH_TIMEOUT(times, 1, 15000);
        if (what == 44) { // RM-AUTH: asked nothing more
            QTest::qWait(500);
            QCOMPARE(times, 1);
            QCOMPARE(sentLog(r), QStringList());
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), QStringList { s(u"scrobble s2") }, 15000);
        QTest::qWait(300);
        QCOMPARE(times, 2);
        QCOMPARE(sentLog(r).size(), 1);
    }

    void writtenWhileItIsAskedForItIsTheFiles()
    {
        // The file is free again while the server is asked, and a rating takes the held play into it: it goes in the file's
        // order, once.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        auto lock = std::make_unique<Exclusive>(r.db());
        QVERIFY(lock->ok);
        countPlay(r, s(u"s2"));
        bool rated = false;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (lock && q.endpoint == QLatin1String("getSong")) {
                lock.reset();
                rated = r.plays->setRating(r.uri(s(u"s3")), 4);
            }
            return 0;
        };
        go(r);
        const QStringList all { s(u"scrobble s1"), s(u"scrobble s2"), s(u"setRating s3 4") };
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r).size(), 3, 15000);
        QVERIFY(rated);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(300);
        QCOMPARE(sentLog(r), all);
        QCOMPARE(asked(r, s(u"getSong")), 1);
    }

    void aLookThatSucceedsBeginsTheCountAnew()
    {
        // Locked for some waits, free, and locked again: five waits in a row is meant.
        Rig r;
        QVERIFY(r.start()); // a wait of 200 ms
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QSignalSpy sent(r.plays.get(), &Plays::sent);
        {
            const Exclusive lock(r.db());
            QVERIFY(lock.ok);
            go(r);
            QTest::qWait(750);
            QCOMPARE(sentLog(r), QStringList());
        }
        QTRY_COMPARE(sent.size(), 1);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        {
            const Exclusive lock(r.db());
            QVERIFY(lock.ok);
            countPlay(r, s(u"s2"));
            r.plays->sendWaiting();
            QTest::qWait(550);
            QCOMPARE(sentLog(r), QStringList { s(u"scrobble s1") });
        }
        QTRY_COMPARE(sentLog(r), (QStringList { s(u"scrobble s1"), s(u"scrobble s2") }));
        QTRY_COMPARE(sent.size(), 2);
    }
};

QTEST_GUILESS_MAIN(RemoteLookRound2Test)
#include "tst_remote_look_r2.moc"
