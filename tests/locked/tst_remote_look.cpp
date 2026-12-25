// LOCKED ACCEPTANCE TEST (BUSY-LOOK: a look into remote.db that fails is not "nothing there"). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LOOK, RM-MBID, RM-PLAYS). Every request goes to the fake.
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
#include <QTimeZone>
#include <QtTest>

#include <dlfcn.h>
#include <functional>

#include <algorithm>
#include <functional>
#include <optional>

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

class RemoteLookTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
        QVERIFY(askBeforeEveryStatement());
    }
    void cleanup() { refuse = nullptr; }

    void aFailedLookNamesNoOther_data()
    {
        QTest::addColumn<QString>("column");
        QTest::addColumn<bool>("rating");
        for (const char16_t *column : { u"id", u"mbid", u"albumId", u"title" })
            for (const bool rating : { false, true })
                QTest::newRow(qPrintable(s(column) + (rating ? s(u", a rating") : s(u", a play")))) << s(column) << rating;
    }
    void aFailedLookNamesNoOther()
    {
        // The song has a new id. The key that finds it cannot be looked by just now, and a later key fits another song.
        QFETCH(QString, column);
        QFETCH(bool, rating);
        Rig r;
        r.before = [&column](FakeSubsonic &f) {
            if (column == QLatin1String("mbid"))
                f.songs[1].mbid = kOne;
        };
        QVERIFY(r.start());
        r.plays->setServers({});
        if (rating)
            QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 4));
        else
            countPlay(r, s(u"s1"));
        FakeSubsonic::Song other = r.fake.songs.at(1);
        other.id = s(u"decoy");
        other.mbid.clear();
        if (column != QLatin1String("id"))
            r.fake.songs[1].id = s(u"real");
        if (column == QLatin1String("mbid")) { // the album's keys fit the decoy
            r.fake.songs[1].albumId = s(u"other");
            r.fake.songs.append(other);
        } else if (column == QLatin1String("albumId")) { // the names fit the decoy
            r.fake.songs[1].title = s(u"Named anew");
            other.albumId = s(u"other");
            r.fake.songs.append(other);
        } else if (column == QLatin1String("title")) {
            r.fake.songs[1].albumId = s(u"other");
        }
        QVERIFY(r.sync());
        QSignalSpy said(r.plays.get(), &Plays::notSent);
        QVERIFY(breakLooksBy(r, column));
        go(r);
        QTest::qWait(700); // three waits
        QCOMPARE(sentLog(r), QStringList());
        QCOMPARE(said.size(), 0);
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        QVERIFY(!r.plays->waiting(s(u"n1")).first().kept);
        QVERIFY(mendLooks(r));
        const QString id = column == QLatin1String("id") ? s(u"s1") : s(u"real");
        QTRY_COMPARE(sentLog(r), QStringList { rating ? s(u"setRating ") + id + s(u" 4") : s(u"scrobble ") + id });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(said.size(), 0);
    }

    void aPlayInMemoryNamesNoOtherEither()
    {
        // As above, for a play the file could not take.
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({});
        QVERIFY(runSql(r.db(), { s(u"CREATE TRIGGER no_play BEFORE INSERT ON pending BEGIN SELECT RAISE(ABORT, 'no'); END") }).isEmpty()
            || r.plays->setRating(r.uri(s(u"s3")), 1)); // the queue's table is made by the first change
        QVERIFY(runSql(r.db(), { s(u"CREATE TRIGGER IF NOT EXISTS no_play BEFORE INSERT ON pending BEGIN SELECT RAISE(ABORT, 'no'); END"), s(u"DELETE FROM pending") }).isEmpty());
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->waiting(s(u"n1")).isEmpty()); // held
        FakeSubsonic::Song other = r.fake.songs.at(1);
        other.id = s(u"decoy");
        other.mbid.clear();
        r.fake.songs[1].id = s(u"real");
        r.fake.songs[1].albumId = s(u"other");
        r.fake.songs.append(other);
        QVERIFY(r.sync());
        QVERIFY(breakLooksBy(r, s(u"mbid")));
        go(r);
        QTest::qWait(700);
        QCOMPARE(sentLog(r), QStringList());
        QSignalSpy sent(r.plays.get(), &Plays::sent);
        QVERIFY(mendLooks(r));
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble real") });
        QTRY_COMPARE(sent.size(), 1); // the answer is taken before the row ends
    }

    void aListsSongIsNotTakenForAnother()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s2") }));
        FakeSubsonic::Song other = r.fake.songs.at(1);
        other.id = s(u"decoy");
        other.albumId = s(u"other");
        r.fake.songs[1].id = s(u"real");
        r.fake.songs[1].title = s(u"Named anew");
        r.fake.songs.append(other);
        r.fake.playlists[0].songIds = { s(u"real"), s(u"s2"), s(u"s3") };
        QVERIFY(r.sync());
        QVERIFY(breakLooksBy(r, s(u"albumId")));
        go(r);
        QTest::qWait(700);
        QCOMPARE(sentLog(r), QStringList());
        QCOMPARE(said.size(), 0);
        QVERIFY(mendLooks(r));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.fake.playlists.at(0).songIds, (QStringList { s(u"real"), s(u"s2") }));
        QCOMPARE(said.size(), 0);
    }

    void theQueuesColumnsNotToldNameNoOther()
    {
        // Which columns the queue has cannot be asked just now: that is not "it has none", so the play is not taken for one
        // with no recording.
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        moveAndDecoy(r);
        QVERIFY(r.sync());
        int refused = 0;
        refuse = [&refused](int action, const QByteArray &a, const QByteArray &b) {
            const bool it = action == kPragma && a == "table_info" && b == "pending";
            refused += it ? 1 : 0;
            return it;
        };
        go(r);
        QTest::qWait(700);
        QVERIFY(refused > 0);
        QCOMPARE(sentLog(r), QStringList());
        refuse = nullptr;
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble real") });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    }

    void anyOneLookThatFailsChangesNothing_data()
    {
        QTest::addColumn<bool>("twin");
        QTest::newRow("the song has a new id, and the album's keys fit another") << false;
        QTest::newRow("the song is there, and so is one with its album's keys") << true;
    }
    void anyOneLookThatFailsChangesNothing()
    {
        // From the send on, the first look into the file is refused, once; in the next round the second; and so on through all
        // of them. Whichever it is: the same two plays go, to the same songs, in their order, and none is said to be gone. The
        // second play is in memory: the file does not take it.
        QFETCH(bool, twin);
        const QStringList expected { twin ? s(u"scrobble s1") : s(u"scrobble real"), s(u"scrobble s3") };
        int asked = 0;
        for (int nth = 1; nth == 1 || asked >= nth - 1; ++nth) {
            const QByteArray at = "look " + QByteArray::number(nth);
            QVERIFY2(nth < 300, "the looks have no end");
            Rig r;
            if (!twin)
                r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
            QVERIFY(r.start());
            r.plays->setRetryMs(50);
            r.plays->setServers({});
            countPlay(r, s(u"s1"));
            if (twin) {
                FakeSubsonic::Song other = r.fake.songs.at(1);
                other.id = s(u"twin");
                r.fake.songs.append(other);
            } else {
                moveAndDecoy(r);
            }
            QVERIFY(r.sync());
            QCOMPARE(runSql(r.db(), { s(u"CREATE TRIGGER no_play BEFORE INSERT ON pending BEGIN SELECT RAISE(ABORT, 'no'); END") }), QString());
            countPlay(r, s(u"s3"));
            QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1); // the other is held
            QSignalSpy said(r.plays.get(), &Plays::notSent);
            asked = 0;
            refuse = [&asked, nth](int action, const QByteArray &, const QByteArray &) { return (action == kSelect || action == kPragma) && ++asked == nth; };
            go(r);
            const bool went = QTest::qWaitFor([&r] { return sentLog(r).size() >= 2; }, 5000);
            QTest::qWait(20);
            refuse = nullptr;
            QVERIFY2(went, (at + ": " + sentLog(r).join(u' ').toUtf8()).constData());
            QVERIFY2(sentLog(r) == expected, (at + ": " + sentLog(r).join(u' ').toUtf8()).constData());
            QVERIFY2(said.isEmpty(), (at + ": said to be gone").constData());
        }
        QVERIFY2(asked > 5, qPrintable(QString::number(asked))); // it was looked at all
        qInfo("%d looks", asked);
    }

    void theFileStandsStillWhileASongIsLookedFor()
    {
        // Another linuxBee's sync lands between two looks: by the recording there was none yet, and by the album's keys there
        // now is another song. The keys of one row are looked for in one state of the file.
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s3"));
        go(r); // the first send makes its indexes
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s3") });
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.songs.removeAt(1);
        QVERIFY(r.sync());
        const QStringList lands {
            s(u"BEGIN IMMEDIATE"),
            s(u"INSERT INTO songs (id, title, album, albumId, albumArtist, track, disc) SELECT 'decoy', title, album, albumId, albumArtist, track, disc FROM pending LIMIT 1"),
            s(u"INSERT INTO songs (id, title, albumId, mbid) VALUES ('real', 'Named anew', 'other', '") + kOne + s(u"')"),
            s(u"COMMIT"),
        };
        bool byRecording = false, tried = false;
        QString error;
        refuse = [&](int action, const QByteArray &a, const QByteArray &b) {
            if (tried || action != kRead || a != "songs")
                return false;
            byRecording = byRecording || b == "mbid";
            if (byRecording && b == "albumId") {
                tried = true;
                error = runSql(r.db(), lands);
            }
            return false;
        };
        go(r);
        QVERIFY(tried);
        QTest::qWait(300);
        refuse = nullptr;
        QVERIFY(!sentLog(r).contains(s(u"scrobble decoy")));
        if (!error.isEmpty())
            QCOMPARE(runSql(r.db(), lands), QString());
        r.plays->sendWaiting();
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble real") });
    }

    void aCarryTakesNoQueueItCouldNotRead()
    {
        // Which columns the old server's queue has cannot be asked as its address is added again: nothing is taken from it,
        // where rows without their recording id would have been. At the next carry they come whole.
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.fake.pre = [](const FakeSubsonic::Request &) { return -1; }; // no play is taken by the server
        r.plays->setServers({ r.server() });
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 3));
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 2);
        r.plays->setServers({});
        Server again = r.server();
        again.key = s(u"n2");
        quintptr donor = 0; // the first queue asked is the old one's
        refuse = [&donor](int action, const QByteArray &a, const QByteArray &b) {
            if (action != kPragma || a != "table_info" || b != "pending")
                return false;
            if (donor == 0)
                donor = asking;
            return asking == donor;
        };
        r.plays->setServers({ again });
        QVERIFY(donor != 0);
        refuse = nullptr;
        r.plays->setServers({});
        r.plays->setServers({ again });
        const QString there = r.remoteData() + s(u"/n2/remote.db");
        QCOMPARE(look(there, s(u"SELECT kind, value, songId, mbid FROM pending ORDER BY seq")), (QStringList { s(u"0|0|s1|") + kOne, s(u"1|3|s1|") + kOne }));
    }

    void aLockedFileKeepsTheOrder()
    {
        // The file cannot be read at all: a play held in memory does not go before the older one in the file, and what waits
        // is not listed as empty.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        {
            Exclusive lock(r.db());
            QVERIFY(lock.ok);
            countPlay(r, s(u"s2"));
            go(r);
            QTest::qWait(700);
            QCOMPARE(sentLog(r), QStringList());
            QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
            QCOMPARE(r.plays->waiting(s(u"n1")).first().songId, s(u"s1"));
        }
        QTRY_COMPARE(sentLog(r), (QStringList { s(u"scrobble s1"), s(u"scrobble s2") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    }

    void aKnownOtherRecordingIsNotTaken_data()
    {
        QTest::addColumn<QString>("his"); // of the song when it was played
        QTest::addColumn<QString>("theirs"); // of the one song that fits
        QTest::addColumn<bool>("byNames");
        QTest::addColumn<bool>("taken");
        for (const bool byNames : { false, true }) {
            const QString by = byNames ? s(u", by the names") : s(u", by the album's id");
            QTest::newRow(qPrintable(s(u"another recording") + by)) << kOne << kTwo << byNames << false;
            QTest::newRow(qPrintable(s(u"it has none") + by)) << kOne << QString() << byNames << true;
            QTest::newRow(qPrintable(s(u"the play has none") + by)) << QString() << kTwo << byNames << true;
            QTest::newRow(qPrintable(s(u"the same, in capitals") + by)) << kOne << kOne.toUpper() << byNames << true;
        }
    }
    void aKnownOtherRecordingIsNotTaken()
    {
        QFETCH(QString, his);
        QFETCH(QString, theirs);
        QFETCH(bool, byNames);
        QFETCH(bool, taken);
        Rig r;
        r.before = [&his](FakeSubsonic &f) { f.songs[1].mbid = his; };
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.songs[1].id = s(u"other");
        r.fake.songs[1].mbid = theirs;
        if (byNames)
            r.fake.songs[1].albumId = s(u"a9");
        QVERIFY(r.sync());
        go(r);
        if (taken) {
            QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble other") });
            return;
        }
        QTest::qWait(400);
        QCOMPARE(sentLog(r), QStringList());
        QCOMPARE(r.plays->keptCount(s(u"n1")), 1);
    }

    void anOlderCatalogueIsNoFailure()
    {
        // A file no open has brought up has no column for the recording: it holds none, and the other keys decide.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.songs[1].id = s(u"new1");
        QVERIFY(r.sync());
        QVERIFY(runSql(r.db(), { s(u"UPDATE pending SET mbid = '") + kOne + s(u"'"), s(u"DROP INDEX IF EXISTS songs_rematch_mbid"), s(u"ALTER TABLE songs DROP COLUMN mbid"), s(u"PRAGMA user_version = 1") }).isEmpty());
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble new1") });
    }

    // Rows owed from N-9a: its builder's two, and two of its review.

    void heldInMemoryKeepsTheRecording()
    {
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({});
        {
            Hold hold(r.db());
            QVERIFY(hold.ok);
            countPlay(r, s(u"s1"));
            QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        }
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 3));
        QCOMPARE(look(r.db(), s(u"SELECT kind, mbid FROM pending ORDER BY seq")), (QStringList { s(u"0|") + kOne, s(u"1|") + kOne }));
    }

    void carriedIntoAQueueNeverBroughtUp()
    {
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        QDir().mkpath(r.remoteData() + s(u"/n2"));
        const QString there = r.remoteData() + s(u"/n2/remote.db");
        QCOMPARE(runSql(there, { s(u"CREATE TABLE pending (seq INTEGER PRIMARY KEY AUTOINCREMENT, songId TEXT NOT NULL, timeMs INTEGER NOT NULL, albumId TEXT, "
                                   u"album TEXT, albumArtist TEXT, disc INTEGER, track INTEGER, title TEXT, kept INTEGER NOT NULL DEFAULT 0)"),
                                   s(u"INSERT INTO pending (songId, timeMs) VALUES ('own', 1797600000000)"), s(u"PRAGMA user_version = 1") }),
            QString());
        r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } });
        QCOMPARE(look(there, s(u"SELECT songId, mbid FROM pending ORDER BY seq")), (QStringList { s(u"s1|") + kOne, s(u"own|NULL") }));
        QCOMPARE(look(there, s(u"PRAGMA user_version")), QStringList { s(u"1") });
    }

    void aRefusedIdHoldsThePlay()
    {
        // The file takes the play and not its recording id: neither is written, it is held and said, and later both are.
        Rig r;
        r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
        QVERIFY(r.start());
        r.plays->setServers({ r.unreached() });
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 1)); // makes the queue
        QCOMPARE(runSql(r.db(), { s(u"CREATE TRIGGER no_id BEFORE UPDATE OF mbid ON pending BEGIN SELECT RAISE(ABORT, 'no'); END") }), QString());
        QSignalSpy held(r.plays.get(), &Plays::notWritten);
        countPlay(r, s(u"s1"));
        QCOMPARE(held.size(), 1);
        QCOMPARE(held.first().at(1).toInt(), 1);
        QCOMPARE(look(r.db(), s(u"SELECT count(*) FROM pending WHERE kind = 0")), QStringList { s(u"0") });
        QCOMPARE(runSql(r.db(), { s(u"DROP TRIGGER no_id") }), QString());
        r.plays->sendWaiting();
        QCOMPARE(look(r.db(), s(u"SELECT songId, mbid FROM pending WHERE kind = 0")), QStringList { s(u"s1|") + kOne });
        QCOMPARE(held.last().at(1).toInt(), 0);
    }

    void aVersionWithoutItsColumnIsBroughtUp()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays.reset();
        QCOMPARE(runSql(r.db(), { s(u"DROP INDEX IF EXISTS songs_rematch_mbid"), s(u"ALTER TABLE songs DROP COLUMN mbid") }), QString());
        QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"2") });
        r.fake.songs[1].mbid = kOne;
        QVERIFY(r.sync());
        QCOMPARE(look(r.db(), s(u"SELECT mbid FROM songs WHERE id = 's1'")), QStringList { kOne });
    }
};

QTEST_GUILESS_MAIN(RemoteLookTest)
#include "tst_remote_look.moc"
