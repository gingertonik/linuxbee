// LOCKED ACCEPTANCE TEST (HELD-PLAYS: a drive that goes and comes back, and plays held in memory). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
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
#include <QFileInfo>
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

namespace {

// The drive with n1's folder goes away, and comes back: its folder is moved aside. What is made at its place meanwhile is under
// the mount point.
struct Drive {
    QString place, aside;
    explicit Drive(const Rig &r)
        : place(r.remoteData() + s(u"/n1"))
        , aside(r.dir.path() + s(u"/drive"))
    {
    }
    bool away() const { return QDir().rename(place, aside); }
    bool back() const { return (!QFileInfo::exists(place) || QDir().rename(place, aside + s(u"-under"))) && QDir().rename(aside, place); }
    bool nothingMade() const { return !QFileInfo::exists(place + s(u"/remote.db")); }
};

const QString kStuck = QStringLiteral("CREATE TRIGGER no_out BEFORE DELETE ON pending BEGIN SELECT RAISE(ABORT, 'no'); END");

void count(Rig &r, const QString &id) // each at its own time
{
    r.nowMs += 1000;
    countPlay(r, id);
}

}

class RemoteHeldPlaysTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
        QVERIFY(askBeforeEveryStatement());
    }
    void cleanup() { refuse = nullptr; }

    void aConfirmedPlayIsNotSentAgainWhenTheDriveIsBack_data()
    {
        QTest::addColumn<int>("meanwhile");
        QTest::newRow("nothing is counted while it is away") << 0;
        QTest::newRow("a play is counted while it is away") << 1;
        QTest::newRow("another program makes a new file there, and a play is counted") << 2;
    }
    void aConfirmedPlayIsNotSentAgainWhenTheDriveIsBack()
    {
        // The server has s1, and its row could not be taken out. It is forgotten only when that row is gone. In the last case s2 has
        // the same row number in the other file, at another time: it is not taken out for s1, and is sent.
        QFETCH(int, meanwhile);
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        count(r, s(u"s1"));
        QCOMPARE(runSql(r.db(), { kStuck }), QString());
        QSignalSpy sent(r.plays.get(), &Plays::sent);
        go(r);
        QTRY_COMPARE(sent.size(), 1);
        const Drive drive(r);
        QVERIFY(drive.away());
        if (meanwhile == 2) {
            QVERIFY(QDir().mkpath(drive.place));
            Catalogue other;
            QVERIFY(other.open(r.db(), s(u"n1"), nullptr));
        }
        if (meanwhile > 0)
            count(r, s(u"s2"));
        r.plays->sendWaiting();
        QTest::qWait(300);
        if (meanwhile != 2)
            QVERIFY(drive.nothingMade());
        QVERIFY(drive.back());
        QCOMPARE(runSql(r.db(), { s(u"DROP TRIGGER no_out") }), QString());
        r.plays->sendWaiting();
        QTRY_VERIFY(look(r.db(), s(u"SELECT songId FROM pending")).isEmpty());
        QTRY_COMPARE(sent.size(), meanwhile > 0 ? 2 : 1);
        QTest::qWait(400);
        QCOMPARE(sentLog(r), meanwhile > 0 ? (QStringList { s(u"scrobble s1"), s(u"scrobble s2") }) : QStringList { s(u"scrobble s1") });
    }

    void playsCountedWhileTheDriveIsAwayAreNotLeftUnderIt()
    {
        // The server is not there either. The plays are held and said; no file is made where the drive is to be. When it is
        // back they are written into it, behind the older one, and go in their order.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.unreached() });
        count(r, s(u"s1"));
        QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
        const Drive drive(r);
        QVERIFY(drive.away());
        QSignalSpy held(r.plays.get(), &Plays::notWritten);
        count(r, s(u"s2"));
        count(r, s(u"s3"));
        QVERIFY(!held.isEmpty());
        QCOMPARE(held.last().at(1).toInt(), 2);
        QVERIFY(drive.nothingMade());
        QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") }); // as last read
        QVERIFY(!r.plays->setRating(r.uri(s(u"s3")), 4)); // refused at the call, not written there
        QVERIFY(drive.nothingMade());
        QVERIFY(drive.back());
        r.plays->sendWaiting();
        QTRY_COMPARE(waitingIds(r, s(u"n1")), (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
        QCOMPARE(held.last().at(1).toInt(), 0);
        go(r);
        r.plays->catalogueSynced(s(u"n1"));
        QTRY_COMPARE(sentLog(r), (QStringList { s(u"scrobble s1"), s(u"scrobble s2"), s(u"scrobble s3") }));
        QTest::qWait(300);
        QCOMPARE(sentLog(r).size(), 3);
    }

    void closedWhileTheDriveIsAwayTheyAreWritten()
    {
        // The last chance: linuxBee closes. They are written where the file should be, and found at a start with the drive still away.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.unreached() });
        const Drive drive(r);
        QVERIFY(drive.away());
        count(r, s(u"s2"));
        QVERIFY(drive.nothingMade());
        r.plays.reset();
        QCOMPARE(look(r.db(), s(u"SELECT songId FROM pending")), QStringList { s(u"s2") });
        r.make();
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s2") });
    }

    void withTheDriveAwayForLongTheyGoByTheirOwnIds()
    {
        // As with a file that cannot be read: after five waits, each asked for first; and not again when the drive is back.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        count(r, s(u"s1"));
        const Drive drive(r);
        QVERIFY(drive.away());
        count(r, s(u"s2"));
        QElapsedTimer t;
        t.start();
        go(r);
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), QStringList { s(u"scrobble s2") }, 15000);
        QVERIFY2(t.elapsed() >= 450, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(asked(r, s(u"getSong"), s(u"s2")), 1);
        QTest::qWait(200);
        QVERIFY(drive.nothingMade());
        QVERIFY(drive.back());
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), (QStringList { s(u"scrobble s2"), s(u"scrobble s1") }), 10000);
        QTest::qWait(300);
        QCOMPARE(sentLog(r).size(), 2);
    }

    void withNoLookMadeTheServerIsAskedFirst_data()
    {
        QTest::addColumn<bool>("file");
        QTest::newRow("no file, and none can be made: the plays are held") << false;
        QTest::newRow("the file's catalogue has no song: the plays are in the file") << true;
    }
    void withNoLookMadeTheServerIsAskedFirst()
    {
        // s1's id has gone from the server, which would answer ok to a play of it and drop it. It is not sent; s2 is.
        QFETCH(bool, file);
        if (!file && ::geteuid() == 0)
            QSKIP("the superuser can write everywhere");
        Rig r;
        QVERIFY(r.start());
        r.plays.reset();
        r.fake.songs[1].id = s(u"real");
        std::unique_ptr<QObject> guard = std::make_unique<QObject>();
        if (file) {
            QCOMPARE(runSql(r.db(), { s(u"DELETE FROM songs") }), QString());
        } else {
            QVERIFY(Drive(r).away());
            const QString folder = r.remoteData();
            QVERIFY(QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner));
            QObject::connect(guard.get(), &QObject::destroyed, [folder] { QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); });
        }
        r.make();
        r.plays->setRetryMs(100);
        QSignalSpy kept(r.plays.get(), &Plays::notSent), held(r.plays.get(), &Plays::notWritten);
        count(r, s(u"s1"));
        count(r, s(u"s2"));
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s2") });
        QTest::qWait(500);
        r.plays->sendWaiting();
        QTest::qWait(300);
        QCOMPARE(sentLog(r), QStringList { s(u"scrobble s2") });
        QCOMPARE(asked(r, s(u"getSong"), s(u"s1")), 1);
        QCOMPARE(asked(r, s(u"getSong"), s(u"s2")), 1);
        if (file) {
            QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
            QCOMPARE(kept.last().at(1).toInt(), 1);
        } else {
            QCOMPARE(held.last().at(1).toInt(), 1);
        }
    }

    void withALookMadeNothingIsAsked()
    {
        // The usual case costs no request more.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        count(r, s(u"s1"));
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s1") });
        QCOMPARE(asked(r, s(u"getSong")), 0);
    }

    void whatTheServerHasNotIsRememberedUntilASync()
    {
        // While the file is held the server says that s1's id is gone. The file is free again before any sync: linuxBee's catalogue
        // still has that id, and the play is not sent by it. After a sync it goes by the new one.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        {
            const Hold hold(r.db()); // it can be read, so the play has its keys, and not written to
            QVERIFY(hold.ok);
            count(r, s(u"s1"));
        }
        r.fake.songs[1].id = s(u"real");
        QSignalSpy kept(r.plays.get(), &Plays::notSent);
        {
            const Exclusive lock(r.db());
            QVERIFY(lock.ok);
            go(r);
            QTRY_COMPARE_WITH_TIMEOUT(asked(r, s(u"getSong"), s(u"s1")), 1, 15000);
            QTest::qWait(50);
        }
        r.plays->sendWaiting();
        QTest::qWait(700);
        QCOMPARE(sentLog(r), QStringList());
        QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
        QVERIFY(!kept.isEmpty());
        QCOMPARE(kept.last().at(1).toInt(), 1);
        QVERIFY(r.sync());
        r.mark = r.fake.requests.size(); // what the sync asked is not the plays'
        r.plays->catalogueSynced(s(u"n1"));
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble real") });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    }

    void whatTheServerHasAgainIsSentAfterASync()
    {
        // (N-7c) The server says that s1's id is gone (a library of its own was away), and then has it again, the same id. A sync says so:
        // the play goes, and is not held for the rest of the run.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        {
            const Hold hold(r.db());
            QVERIFY(hold.ok);
            count(r, s(u"s1"));
        }
        const FakeSubsonic::Song away = r.fake.songs.takeAt(1);
        {
            const Exclusive lock(r.db());
            QVERIFY(lock.ok);
            go(r);
            QTRY_COMPARE_WITH_TIMEOUT(asked(r, s(u"getSong"), s(u"s1")), 1, 15000);
            QTest::qWait(50);
        }
        r.fake.songs.insert(1, away);
        r.plays->sendWaiting();
        QTest::qWait(500);
        QCOMPARE(sentLog(r), QStringList());
        QVERIFY(r.sync());
        r.mark = r.fake.requests.size();
        r.plays->catalogueSynced(s(u"n1"));
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s1") });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    }

    void oneThatIsNeverAnsweredHoldsNoOtherBack_data()
    {
        QTest::addColumn<int>("what");
        QTest::newRow("another error of the server's") << 10;
        QTest::newRow("a gateway's 502") << -502;
        QTest::newRow("the connection is cut") << -1;
    }
    void oneThatIsNeverAnsweredHoldsNoOtherBack()
    {
        // The file is held whole. The question for s1 is never answered well: the others have their turn. It is asked again, and goes
        // when it is.
        QFETCH(int, what);
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(100);
        r.plays->setServers({});
        const Exclusive lock(r.db());
        QVERIFY(lock.ok);
        for (const QString &id : { s(u"s1"), s(u"s2"), s(u"s3") })
            count(r, id);
        bool well = false;
        r.fake.pre = [&well, what](const FakeSubsonic::Request &q) {
            return !well && q.endpoint == QLatin1String("getSong") && q.query.queryItemValue(s(u"id")) == QLatin1String("s1") ? what : 0;
        };
        go(r);
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), (QStringList { s(u"scrobble s2"), s(u"scrobble s3") }), 15000);
        well = true;
        QTRY_COMPARE_WITH_TIMEOUT(sentLog(r), (QStringList { s(u"scrobble s2"), s(u"scrobble s3"), s(u"scrobble s1") }), 15000);
    }

    void theWaitIsSpreadWide()
    {
        // 30 to 45 s, here 200 to 300 ms: a program that holds the file for long, at nearly the same period, is out of step soon.
        // Every look is refused; the first question of each is noted. Twelve waits all below 230 ms: once in two million runs.
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(200);
        r.plays->setServers({});
        count(r, s(u"s1"));
        QList<qint64> looks;
        QElapsedTimer t;
        t.start();
        refuse = [&](int action, const QByteArray &, const QByteArray &) {
            if (action == kSelect && (looks.isEmpty() || t.elapsed() - looks.last() > 100))
                looks.append(t.elapsed());
            return action == kSelect;
        };
        go(r);
        QTRY_VERIFY_WITH_TIMEOUT(looks.size() > 12, 10000);
        refuse = nullptr;
        qint64 least = 100000, most = 0;
        for (qsizetype i = 1; i < 13; ++i) {
            least = std::min(least, looks.at(i) - looks.at(i - 1));
            most = std::max(most, looks.at(i) - looks.at(i - 1));
        }
        QVERIFY2(least >= 190, qPrintable(QString::number(least)));
        QVERIFY2(most > 230, qPrintable(QString::number(most)));
    }

    void aFileMadeThroughALinkIsTheOwnersAlone()
    {
        // n1/remote.db is a link to a file that is not there yet. It is made at the link's end, 0600 as any other.
        Rig r;
        QVERIFY(r.start());
        r.plays.reset();
        const QString target = r.dir.path() + s(u"/elsewhere.db");
        QVERIFY(QFile::rename(r.db(), r.db() + s(u".was")));
        QVERIFY(QFile::link(target, r.db()));
        r.make();
        r.plays->setServers({});
        count(r, s(u"s1"));
        QCOMPARE(look(target, s(u"SELECT songId FROM pending")), QStringList { s(u"s1") });
        const QFile::Permissions others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
        QVERIFY(!(QFile::permissions(target) & others));
    }
};

QTEST_GUILESS_MAIN(RemoteHeldPlaysTest)
#include "tst_remote_held_plays.moc"
