// LOCKED ACCEPTANCE TEST (N-9a: a song's MusicBrainz recording id, and an older remote.db brought up). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed
// to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-MBID). musicBrainzId is the RECORDING's id (Navidrome fills it from
// MbzRecordingID), so two songs may share one. The old files are made here by SQL, in the shapes N-6 and
// N-7a wrote; N-8a's by the program itself, the new column then taken out.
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

#include <algorithm>
#include <functional>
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

class RemoteMbidTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aSyncStoresTheRecordingId();
    void anIdOfTheWrongTypeStopsThePass();
    void anOldFileIsBroughtUpAndKeepsItsQueue_data();
    void anOldFileIsBroughtUpAndKeepsItsQueue();
    void anUpgradeBrokenOffLeavesTheFileAsItWas_data();
    void anUpgradeBrokenOffLeavesTheFileAsItWas();
    void anOldQueueIsSentInItsOrder();
    void anOldQueueWithAnEditIsBroughtUp();
    void anOldQueueIsReadThoughTheFileTakesNoWrite_data();
    void anOldQueueIsReadThoughTheFileTakesNoWrite();
    void anOldQueueOfARemovedServerIsCarried();
    void aNewerFileIsNotTakenDown();
    void aVanishedSongIsFoundByItsRecording();
    void aSharedRecordingDoesNotDecide();
    void noRecordingIdMatchesNothing();
    void theRecordingIsCarriedWithThePlay();
};

void RemoteMbidTest::aSyncStoresTheRecordingId()
{
    // RM-MBID: `musicBrainzId` is stored as sent; a song sent without one, or with an empty one, has none.
    Rig r;
    r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
    QVERIFY(r.start());
    QCOMPARE(look(r.db(), s(u"SELECT mbid FROM songs WHERE id = 's1'")), QStringList { kOne });
    QCOMPARE(look(r.db(), s(u"SELECT count(*) FROM songs WHERE coalesce(mbid, '') = ''")), QStringList { s(u"4") });
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"2") });
}

void RemoteMbidTest::anIdOfTheWrongTypeStopsThePass()
{
    // RM-SYNC, round 4's rule for every field read: absent or a string; anything else stops the pass, nothing stored.
    Rig r;
    QVERIFY(r.start());
    r.fake.songs[1].title = s(u"Changed");
    r.fake.mbidAsNumber = true;
    QVERIFY(!r.sync());
    QCOMPARE(look(r.db(), s(u"SELECT count(*) FROM songs WHERE title = 'Changed'")), QStringList { s(u"0") });
}

void RemoteMbidTest::anOldFileIsBroughtUpAndKeepsItsQueue_data()
{
    QTest::addColumn<bool>("changes");
    QTest::newRow("as N-6 wrote it") << false;
    QTest::newRow("as N-7a wrote it") << true;
}

void RemoteMbidTest::anOldFileIsBroughtUpAndKeepsItsQueue()
{
    // RM-MBID, the upgrade: opening the catalogue brings a file of schema 1 to 2. The queue is the same, row by row
    // (seq, order, kept, a change's kind and value), and so are the songs, lists and records.
    QFETCH(bool, changes);
    Rig r;
    QCOMPARE(makeOld(r, changes), QString());
    const QString songs = s(u"SELECT id, title, album, albumId, albumArtist, track, disc FROM songs ORDER BY id");
    const QString kinds = s(u"SELECT seq, kind, value FROM pending ORDER BY seq");
    const QStringList queue = look(r.db(), kOldQueue), held = look(r.db(), songs);
    const QStringList was = changes ? look(r.db(), kinds) : QStringList();
    QCOMPARE(queue.size(), changes ? 5 : 3);
    for (int time = 0; time < 2; ++time) { // and opened again: nothing more happens
        Catalogue c;
        QString error;
        QVERIFY2(c.open(r.db(), s(u"n1"), &error), qPrintable(error));
        QCOMPARE(c.songCount(), 5);
        QCOMPARE(c.playlistSongs(s(u"pl1")), QStringList { s(u"s1") });
    }
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"2") });
    QCOMPARE(look(r.db(), kOldQueue), queue);
    QCOMPARE(look(r.db(), songs), held);
    if (changes)
        QCOMPARE(look(r.db(), kinds), was);
    QCOMPARE(look(r.db(), s(u"SELECT donor, last FROM carried")), QStringList { s(u"n7|12") });
    QCOMPARE(look(r.db(), s(u"SELECT count(*) FROM songs WHERE mbid IS NOT NULL")), QStringList { s(u"0") });
    makePlays(r);
    QCOMPARE(waitingIds(r, s(u"n1")).size(), changes ? 5 : 3);
}

void RemoteMbidTest::anUpgradeBrokenOffLeavesTheFileAsItWas_data()
{
    QTest::addColumn<QString>("stuck");
    QTest::newRow("at the queue") << s(u"pending");
    QTest::newRow("at the songs") << s(u"songs");
}

void RemoteMbidTest::anUpgradeBrokenOffLeavesTheFileAsItWas()
{
    // RM-MBID, the upgrade: one of the two tables cannot be altered (SQLite alters no virtual table), so the upgrade
    // breaks off after the other, or before it, whichever goes first. Nothing of it is left: neither column, nor the
    // version. With the table a plain one again the file is brought up.
    QFETCH(QString, stuck);
    Rig r;
    QCOMPARE(makeOld(r, true), QString());
    const QString copy = r.dir.path() + s(u"/plain.db");
    QVERIFY(QFile::copy(r.db(), copy));
    QCOMPARE(runSql(r.db(), { s(u"DROP TABLE ") + stuck, s(u"CREATE VIRTUAL TABLE %1 USING fts5(id, songId)").arg(stuck) }),
        QString());
    const QString schema = s(u"SELECT name, sql FROM sqlite_master ORDER BY name");
    const QStringList was = look(r.db(), schema);
    const QString rows = stuck == s(u"songs") ? s(u"SELECT * FROM pending ORDER BY seq") : s(u"SELECT * FROM songs ORDER BY id");
    const QStringList held = look(r.db(), rows); // every column of the plain table's rows: the queue, or the songs
    QCOMPARE(held.size(), 5);
    {
        Catalogue c;
        c.open(r.db(), s(u"n1"), nullptr); // whether it opens is not said here: what it leaves is
    }
    QCOMPARE(look(r.db(), schema), was);
    QCOMPARE(look(r.db(), rows), held);
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"1") });
    QVERIFY(QFile::remove(r.db()));
    QVERIFY(QFile::rename(copy, r.db()));
    Catalogue c;
    QVERIFY(c.open(r.db(), s(u"n1"), nullptr));
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"2") });
    QCOMPARE(look(r.db(), s(u"SELECT count(*) FROM pending")), QStringList { s(u"5") });
}

void RemoteMbidTest::anOldQueueIsSentInItsOrder()
{
    // RM-MBID, the upgrade, from start to end: Plays opens the old file before any sync has; the sync brings it up; the
    // two plays, the rating and the Love go out in their order, and the kept play stays, not sent.
    Rig r;
    QVERIFY(startOn(r));
    QCOMPARE(makeOld(r, true), QString());
    makePlays(r);
    r.plays->setServers({ r.server() });
    QCOMPARE(waitingIds(r, s(u"n1")).size(), 5);
    QVERIFY(r.sync());
    r.mark = r.fake.requests.size();
    r.plays->catalogueSynced(s(u"n1"));
    const QStringList expected { s(u"scrobble s1"), s(u"scrobble s2"), s(u"setRating s3 4") };
    QTRY_VERIFY(!r.fake.requestsTo(s(u"star")).isEmpty()); // the last of the four
    QTest::qWait(300);
    QCOMPARE(sentLog(r), expected);
    QCOMPARE(r.fake.requestsTo(s(u"star")).size(), 1);
    QCOMPARE(r.fake.requestsTo(s(u"star")).first().query.queryItemValue(s(u"id")), s(u"s4"));
    QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"gone") });
}

void RemoteMbidTest::anOldQueueWithAnEditIsBroughtUp()
{
    // RM-MBID, the upgrade, a queue with a list edit in it, as N-8a wrote it: every column of every row the same, and
    // the play, the rating, the edit and the play are sent in their order.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s4"), s(u"s4") }));
    countPlay(r, s(u"s2"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 4);
    r.plays.reset();
    QCOMPARE(takeMbidOut(r.db()), QString());
    const QStringList columns = look(r.db(), s(u"SELECT name FROM pragma_table_info('pending')"));
    const QString all = s(u"SELECT ") + columns.join(u',') + s(u" FROM pending ORDER BY seq");
    const QStringList queue = look(r.db(), all);
    QCOMPARE(queue.size(), 4);
    makePlays(r);
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 4); // read before the catalogue is opened
    r.plays.reset();
    {
        Catalogue c;
        QVERIFY(c.open(r.db(), s(u"n1"), nullptr));
        QCOMPARE(c.playlistSongs(s(u"pl1")), (QStringList { s(u"s4"), s(u"s4") }));
    }
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"2") });
    QCOMPARE(look(r.db(), all), queue);
    makePlays(r);
    r.plays->setServers({ r.server() });
    r.mark = r.fake.requests.size();
    r.plays->catalogueSynced(s(u"n1"));
    const QStringList expected { s(u"scrobble s1"), s(u"setRating s3 4"), s(u"getPlaylist pl1"),
        s(u"createPlaylist pl1 Mix s4,s4"), s(u"scrobble s2") };
    QTRY_VERIFY(sentLog(r).size() >= expected.size());
    QTest::qWait(300);
    QCOMPARE(sentLog(r), expected);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemoteMbidTest::anOldQueueIsReadThoughTheFileTakesNoWrite_data()
{
    anOldFileIsBroughtUpAndKeepsItsQueue_data();
}

void RemoteMbidTest::anOldQueueIsReadThoughTheFileTakesNoWrite()
{
    // RM-MBID, the upgrade: the file cannot be brought up now (another writer holds it): what waits in it is still
    // listed, never taken for an empty queue, and nothing in the file changes. Once it is free it is brought up.
    QFETCH(bool, changes);
    Rig r;
    QCOMPARE(makeOld(r, changes), QString());
    const QStringList queue = look(r.db(), kOldQueue);
    const qsizetype count = changes ? 5 : 3;
    {
        Hold hold(r.db());
        QVERIFY(hold.ok);
        makePlays(r);
        QCOMPARE(waitingIds(r, s(u"n1")).size(), count);
        QVERIFY(readCatalogueTrack(r.db(), s(u"n1"), s(u"s1")).has_value()); // an old song still plays
    }
    QCOMPARE(look(r.db(), kOldQueue), queue);
    Catalogue c;
    QVERIFY(c.open(r.db(), s(u"n1"), nullptr));
    QCOMPARE(look(r.db(), kOldQueue), queue);
    QCOMPARE(waitingIds(r, s(u"n1")).size(), count);
}

void RemoteMbidTest::anOldQueueOfARemovedServerIsCarried()
{
    // RM-MBID, the upgrade: n1 was removed before linuxBee was brought up, so no sync opens its file again, and its
    // folder takes no write. Its address added again as n2: its plays are carried and sent, once.
    if (::geteuid() == 0)
        QSKIP("a read-only folder does not stop root");
    Rig r;
    QVERIFY(startOn(r));
    QCOMPARE(makeOld(r, false), QString());
    // the address as linuxBee itself writes it; then the old file again, for that opening may have brought it up
    makePlays(r);
    r.plays->setServers({ r.server() });
    r.plays.reset();
    const QStringList address = look(r.db(), s(u"SELECT address FROM queue_for"));
    QCOMPARE(address.size(), 1);
    QVERIFY(QFile::remove(r.db()));
    QCOMPARE(makeOld(r, false), QString());
    QCOMPARE(runSql(r.db(), { s(u"INSERT INTO queue_for VALUES ('%1')").arg(address.first()) }), QString());
    const QString folder = r.remoteData() + s(u"/n1");
    QFile::setPermissions(r.db(), QFile::ReadOwner);
    QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner);
    makePlays(r);
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } });
    const QStringList carried = waitingIds(r, s(u"n2"));
    QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    QFile::setPermissions(r.db(), QFile::ReadOwner | QFile::WriteOwner);
    QCOMPARE(carried, (QStringList { s(u"s1"), s(u"gone"), s(u"s2") }));
}

void RemoteMbidTest::aNewerFileIsNotTakenDown()
{
    // RM-MBID: a file a later linuxBee wrote keeps its version.
    Rig r;
    QVERIFY(r.start());
    QCOMPARE(runSql(r.db(), { s(u"PRAGMA user_version = 7") }), QString());
    Catalogue c;
    QVERIFY(c.open(r.db(), s(u"n1"), nullptr));
    QCOMPARE(look(r.db(), s(u"PRAGMA user_version")), QStringList { s(u"7") });
}

void RemoteMbidTest::aVanishedSongIsFoundByItsRecording()
{
    // RM-MBID: a song re-tagged whole (id, album, title, track) keeps its recording: a play that waits goes to it,
    // before the album's keys are tried (here they fit another song).
    Rig r;
    r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
    QVERIFY(r.start());
    r.plays->setServers({});
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    FakeSubsonic::Song *was = songOf(r, s(u"s1"));
    FakeSubsonic::Song decoy = *was;
    was->id = s(u"new1");
    was->title = s(u"Another title");
    was->album = s(u"Another album");
    was->albumId = s(u"other");
    was->track = 9;
    decoy.id = s(u"decoy");
    decoy.mbid.clear();
    r.fake.songs.append(decoy);
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_COMPARE(r.scrobbles().size(), 1);
    QCOMPARE(r.scrobbles().first().first, s(u"new1"));
}

void RemoteMbidTest::aSharedRecordingDoesNotDecide()
{
    // RM-MBID: two songs have the recording (an album's and a compilation's): the album's keys decide, as before; with
    // none that fits, the play is kept, never sent to one of the two.
    Rig r;
    r.before = [](FakeSubsonic &f) {
        f.songs[1].mbid = kOne;
        f.songs[2].mbid = kOne;
        f.songs[3].mbid = kOne;
    };
    QVERIFY(r.start());
    r.plays->setServers({});
    countPlay(r, s(u"s1"));
    countPlay(r, s(u"s2"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 2);
    songOf(r, s(u"s1"))->id = s(u"new1"); // its album, disc and track are the same
    FakeSubsonic::Song *moved = songOf(r, s(u"s2"));
    moved->id = s(u"new2");
    moved->title = s(u"Another title");
    moved->album = s(u"Another album");
    moved->albumId = s(u"other");
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(!r.scrobbles().isEmpty());
    QTest::qWait(400);
    QCOMPARE(r.scrobbles().size(), 1);
    QCOMPARE(r.scrobbles().first().first, s(u"new1"));
    QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s2") });
}

void RemoteMbidTest::noRecordingIdMatchesNothing()
{
    // RM-MBID: a play whose song had no recording id is not matched to the one song that has none either.
    Rig r;
    r.before = [](FakeSubsonic &f) {
        for (int i = 0; i < f.songs.size(); ++i)
            if (i != 1)
                f.songs[i].mbid = kOne + QString::number(i);
    };
    QVERIFY(r.start());
    r.plays->setServers({});
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    FakeSubsonic::Song *was = songOf(r, s(u"s1"));
    was->id = s(u"stranger");
    was->title = s(u"Another title");
    was->album = s(u"Another album");
    was->albumId = s(u"other");
    was->track = 9;
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTest::qWait(500);
    QVERIFY(r.scrobbles().isEmpty());
    QCOMPARE(waitingIds(r, s(u"n1")), QStringList { s(u"s1") });
}

void RemoteMbidTest::theRecordingIsCarriedWithThePlay()
{
    // RM-MBID: a play carried to another name of its server keeps its recording id.
    Rig r;
    r.before = [](FakeSubsonic &f) { f.songs[1].mbid = kOne; };
    QVERIFY(r.start());
    r.plays->setServers({ r.server() }); // the address is known
    r.plays->setServers({});
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.plays->setServers({ { s(u"n2"), r.fake.url(), r.fake.key } });
    QCOMPARE(waitingIds(r, s(u"n2")), QStringList { s(u"s1") });
    QCOMPARE(look(r.remoteData() + s(u"/n2/remote.db"), s(u"SELECT mbid FROM pending")), QStringList { kOne });
}

QTEST_GUILESS_MAIN(RemoteMbidTest)
#include "tst_remote_mbid.moc"
