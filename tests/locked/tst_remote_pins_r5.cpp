// LOCKED ACCEPTANCE TEST (N-9b1 round 5: a copy moves only as the very same file; what keeps a pinned song out is said). Written
// by the planner, not the builder; the first three functions are the reviewer's. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PIN). Every request goes to the fake.
#pragma GCC diagnostic ignored "-Wunused-function"

#include <QDir>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <optional>

#include <functional>

#include <dlfcn.h>
#include <unistd.h>

#include "remote/pins.h"
#include "remote/remote.h"
#include "remote/servers.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

constexpr auto Album = Pins::Kind::Album;
constexpr auto Playlist = Pins::Kind::Playlist;

struct Rig {
    QTemporaryDir dir;
    FakeSubsonic fake;
    std::unique_ptr<Pins> pins;
    qint64 driveFree = 1000000000000; // what the drive says it has
    SyncReport last;

    QString remoteData() const { return dir.path() + s(u"/data/remote"); }
    // (N-9b1 round 3) n1 is at the fake's own address; another name at a path of it, as behind a proxy: another server, with
    // the same songs. What is kept is in the folder of the address.
    QString pathOf(const QString &key) const { return key == s(u"n1") ? QString() : u'/' + key; }
    QString keptAt(const QString &address) const
    {
        return remoteData() + s(u"/kept/") + QString::fromLatin1(QCryptographicHash::hash(address.toUtf8(), QCryptographicHash::Sha256).toHex());
    }
    QString kept(const QString &key = s(u"n1")) const { return keptAt(fake.url().toString() + pathOf(key)); }
    QString files(const QString &key = s(u"n1")) const { return kept(key) + s(u"/files"); }
    Server server(const QString &key = s(u"n1")) const { return again(key, key); }
    Server again(const QString &key, const QString &as) const // key's server, added again as `as`
    {
        QUrl address = fake.url();
        address.setPath(pathOf(key));
        return { as, address, fake.key };
    }
    Server mute(const QString &key = s(u"n1")) const { return { key, server(key).address, QString() }; } // its key was not read
    QString uri(const QString &id, const QString &key = s(u"n1")) const { return songUri(key, id); }

    // Six songs, two albums (a0: s0 to s2, a1: s3 to s5), a list pl1 (s0, s4, s0). Song i is 60,000 + 1,000 i bytes.
    bool start()
    {
        if (!fake.listen())
            return false;
        fake.prefixes = { s(u"/n2"), s(u"/n3"), s(u"/n4") };
        fake.fill(6, 3);
        for (int i = 0; i < 6; ++i)
            setAudio(i, 60000 + 1000 * i, char('a' + i));
        FakeSubsonic::Playlist mix;
        mix.id = s(u"pl1");
        mix.name = s(u"Mix");
        mix.songIds = { s(u"s0"), s(u"s4"), s(u"s0") };
        fake.playlists.append(mix);
        if (!sync())
            return false;
        make();
        pins->setServers({ server() });
        return true;
    }
    void setAudio(int i, qint64 size, char c)
    {
        fake.songs[i].audio = QByteArray(size, c);
        fake.songs[i].size = size;
    }
    void make()
    {
        pins = std::make_unique<Pins>(remoteData());
        pins->setDriveRoom([this](const QString &) { return driveFree; }, 1000);
        pins->setTimeoutMs(3000);
        pins->setRetryMs(200);
    }
    // A sync of the server into `key`'s catalogue; its report in `last`.
    bool sync(const QString &key = s(u"n1"))
    {
        QDir().mkpath(remoteData() + u'/' + key);
        Catalogue catalogue;
        if (!catalogue.open(remoteData() + u'/' + key + s(u"/remote.db"), key, nullptr))
            return false;
        Sync run(server(key), &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &r) { report = r; });
        run.start();
        QElapsedTimer t;
        t.start();
        while (!report && t.elapsed() < 30000)
            QTest::qWait(10);
        if (report)
            last = *report;
        return report && report->completed;
    }
    bool syncAndTell()
    {
        const bool ok = sync();
        pins->catalogueSynced(s(u"n1"), last);
        return ok;
    }
    QByteArray copyOf(const QString &id, const QString &key = s(u"n1")) const
    {
        QFile f(pins->localCopy(uri(id, key)));
        return f.fileName().isEmpty() || !f.open(QIODevice::ReadOnly) ? QByteArray() : f.readAll();
    }
    bool whole(const QStringList &ids) const
    {
        for (const QString &id : ids)
            if (pins->localCopy(uri(id)).isEmpty())
                return false;
        return true;
    }
    int streams() const { return int(fake.requestsTo(s(u"stream")).size()); }
    QStringList in(const QString &folder) const
    {
        return QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    }
    // Every file under the test's folder but those in n1/files and the databases: path and content.
    QStringList outside() const
    {
        QStringList out;
        QDirIterator it(dir.path(), QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (path.startsWith(files() + u'/') || path == files() || path == kept() || path == remoteData() + s(u"/kept") || path.contains(s(u"remote.db")) || path.contains(s(u"kept.db")))
                continue;
            QFile f(path);
            out.append(path + u'=' + (QFileInfo(path).isFile() && f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll().toHex()) : s(u"-")));
        }
        out.sort();
        return out;
    }
};

bool put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

}


#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

namespace {

// One statement on a connection of the test's; the first value of each row.
QStringList sqlOn(const QString &path, const QString &text)
{
    QStringList out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"pins-look"));
        db.setDatabaseName(path);
        QSqlQuery q(db);
        if (!db.open() || !q.exec(text))
            out.append(s(u"ERROR ") + q.lastError().text());
        while (q.isActive() && q.next())
            out.append(q.value(0).toString());
        q.clear();
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"pins-look"));
    return out;
}

bool wholeAt(const Rig &r, const QString &key, const QStringList &ids)
{
    for (const QString &id : ids)
        if (r.copyOf(id, key).isEmpty())
            return false;
    return true;
}

const QStringList kAlbum { QStringLiteral("s0"), QStringLiteral("s1"), QStringLiteral("s2") };
const QStringList kOther { QStringLiteral("s3"), QStringLiteral("s4"), QStringLiteral("s5") };

bool pinnedWhole(Rig &r)
{
    return r.pins->pin(s(u"n1"), Album, s(u"a0")) && QTest::qWaitFor([&r] { return r.whole(kAlbum); }, 10000);
}

}

namespace {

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

}

namespace {

struct Two { // this server's songs and albums, with a second release (aY) of a0's name and recordings; and another server's, that has only that
    QList<FakeSubsonic::Song> here, theirs;
    QList<FakeSubsonic::Album> hereAlbums, theirAlbums;
};

Two twoReleases(Rig &r, bool recordings)
{
    if (recordings)
        for (int i = 0; i < 6; ++i)
            r.fake.songs[i].mbid = s(u"r%1").arg(i);
    Two two { r.fake.songs, r.fake.songs, r.fake.albums, r.fake.albums };
    for (int i = 0; i < 3; ++i) {
        FakeSubsonic::Song other = r.fake.songs[i];
        other.id = s(u"y%1").arg(i);
        other.albumId = s(u"aY");
        other.audio = QByteArray(80000 + i, 'y');
        other.size = other.audio.size();
        two.here.append(other);
        other.id = s(u"z%1").arg(i); // ids of its own; the album's is a hash of its tags
        two.theirs[i] = other;
    }
    FakeSubsonic::Album second = r.fake.albums.first();
    second.id = s(u"aY");
    two.hereAlbums.append(second);
    two.theirAlbums[0] = second;
    return two;
}

void shows(Rig &r, const QList<FakeSubsonic::Song> &songs, const QList<FakeSubsonic::Album> &albums)
{
    r.fake.songs = songs;
    r.fake.albums = albums;
}

QString markOf(const Rig &r)
{
    return sqlOn(r.remoteData() + s(u"/n1/remote.db"), s(u"SELECT address FROM catalogue_for")).join(u',');
}

}

namespace {

// Another program's write, all or none, that waits for nobody.
bool writeNow(const QString &path, const QStringList &statements)
{
    bool wrote = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"write-now"));
        db.setDatabaseName(path);
        db.setConnectOptions(s(u"QSQLITE_BUSY_TIMEOUT=0"));
        wrote = db.open() && QSqlQuery(db).exec(s(u"BEGIN IMMEDIATE"));
        for (const QString &sql : statements)
            wrote = wrote && QSqlQuery(db).exec(sql);
        wrote = wrote && QSqlQuery(db).exec(s(u"COMMIT"));
        if (!wrote)
            QSqlQuery(db).exec(s(u"ROLLBACK"));
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"write-now"));
    return wrote;
}

QString catalogueOf(const Rig &r, const QString &key = s(u"n1"))
{
    return r.remoteData() + u'/' + key + s(u"/remote.db");
}

}

class RemotePinsR5Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aPartlyFetchedAlbumIsNotFollowedByItsName();
    void aSyncThatBrokeOffOverAnotherServersFileIsNoNews();
    void aHeldPassOverAFileWithNoAddressGivesNoCopyAway_data();
    void aHeldPassOverAFileWithNoAddressGivesNoCopyAway();
    void anotherReleaseUnderTheSameAlbumIdTakesNoCopy_data();
    void anotherReleaseUnderTheSameAlbumIdTakesNoCopy();
    void aCountBelowZeroIsNone_data();
    void aCountBelowZeroIsNone();
    void aDamagedCopyMakesRoomForItself();
    void aSongTheCapKeepsOutIsSaidAndComesWhenItIsRaised();
    void aFolderThatStopsTheFetchesIsNamed_data();
    void aFolderThatStopsTheFetchesIsNamed();
};

void RemotePinsR5Test::aPartlyFetchedAlbumIsNotFollowedByItsName()
{
    // a0 is pinned; s1 and s2 have their copies, s0 could not be fetched yet. a0's drive is away on the server for one honest, whole
    // sync, and another release of the name is there: s0, which has no copy, may be its song. The pin stays a0's: moved, s1 and s2
    // would be taken out of it, and their copies removed, when the drive is back.
    Rig r;
    QVERIFY(r.start());
    const Two two = twoReleases(r, true);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    r.fake.streamAs = [](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == s(u"s0") ? -404 : 0; };
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s1"), s(u"s2") }));
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeFirst();
    QVERIFY(r.syncAndTell());
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    QVERIFY(r.pins->pins(s(u"n1")).first().gone);
    r.fake.streamAs = nullptr;
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole(kAlbum));
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), two.here[i].audio);
    int again = 0;
    for (const FakeSubsonic::Request &q : r.fake.requestsTo(s(u"stream")))
        again += q.query.queryItemValue(s(u"id")) == s(u"s1");
    QCOMPARE(again, 1);
}

void RemotePinsR5Test::aSyncThatBrokeOffOverAnotherServersFileIsNoNews()
{
    // n1/remote.db is another server's, and the ids meet: there s0 to s2 are another release's songs, of other sizes, and a0 has one
    // song more. The sync breaks off. Nothing of that file is this server's: the pin's name, its songs and what is known of each stay.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    for (const char16_t *text : { u"UPDATE catalogue_for SET address = 'http://127.0.0.1:1'", u"UPDATE songs SET title = 'Else', size = size + 5000, mbid = 'q' WHERE albumId = 'a0'",
             u"UPDATE songs SET albumId = 'a0' WHERE id = 's3'", u"UPDATE albums SET name = 'Else' WHERE id = 'a0'" })
        QCOMPARE(sqlOn(catalogueOf(r), s(text)), QStringList());
    const QString list = r.kept() + s(u"/kept.db");
    const QString look = s(u"SELECT songId || title || want || coalesce(mbid, '') FROM kept_songs ORDER BY songId");
    const QStringList was = sqlOn(list, look);
    r.fake.scanning = true;
    QVERIFY(!r.syncAndTell());
    QTest::qWait(300);
    const Pins::Pinned pin = r.pins->pins(s(u"n1")).first();
    QCOMPARE(pin.name, s(u"Album 0"));
    QCOMPARE(pin.songs, 3);
    QCOMPARE(sqlOn(list, look), was);
    QCOMPARE(r.streams(), 3);
    QVERIFY(r.whole(kAlbum));
}

void RemotePinsR5Test::aHeldPassOverAFileWithNoAddressGivesNoCopyAway_data()
{
    QTest::addColumn<bool>("recordings");
    QTest::newRow("the releases have recording ids of their own") << true;
    QTest::newRow("no recording ids") << false;
}
void RemotePinsR5Test::aHeldPassOverAFileWithNoAddressGivesNoCopyAway()
{
    // n1/remote.db has no address and was another server's, and the ids meet: there s0 to s2 are aY's songs, another release of a0's
    // name, which this server has under other ids. This server's first pass is held, a0's drive being away; the next is whole, and the
    // drive still away. What the file said of s0 to s2 was never this server's: the pin stays a0's, and every copy the one it was.
    QFETCH(bool, recordings);
    Rig r;
    QVERIFY(r.start());
    Two two = twoReleases(r, recordings);
    if (recordings)
        for (int i = 0; i < 3; ++i)
            two.here[6 + i].mbid = s(u"q%1").arg(i);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QVERIFY(pinnedWhole(r));
    QStringList other { s(u"DROP TABLE catalogue_for"), s(u"DELETE FROM songs WHERE albumId = 'aY'"), s(u"DELETE FROM albums WHERE id = 'a0'"),
        s(u"UPDATE songs SET albumId = 'aY', size = size + 20000 WHERE albumId = 'a0'") };
    if (recordings)
        other.append(s(u"UPDATE songs SET mbid = 'q' || substr(id, 2) WHERE albumId = 'aY'"));
    for (int i = 0; i < 3; ++i) // the very sizes of this server's aY
        other.append(s(u"UPDATE songs SET size = %1 WHERE id = 's%2'").arg(80000 + i).arg(i));
    for (const QString &text : std::as_const(other))
        QCOMPARE(sqlOn(catalogueOf(r), text), QStringList());
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeFirst();
    const QList<FakeSubsonic::Song> away = r.fake.songs;
    r.fake.songs.append(r.fake.songs.last()); // a song shown twice: fewer are read than counted
    QVERIFY(r.syncAndTell());
    QVERIFY(r.last.removalsHeld);
    r.fake.songs = away;
    QVERIFY(r.syncAndTell());
    QVERIFY(!r.last.removalsHeld);
    QTest::qWait(500);
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), two.here[i].audio);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), two.here[i].audio);
}

namespace {

const QString kUsedUp = QStringLiteral("The room for kept songs is used up: pinned songs are not being fetched.");

// The names of a0's copies, by song.
QString fileOf(const Rig &r, const QString &song)
{
    return r.files() + u'/' + sqlOn(r.kept() + s(u"/kept.db"), s(u"SELECT file FROM kept_songs WHERE songId = '%1'").arg(song)).value(0);
}

}

void RemotePinsR5Test::anotherReleaseUnderTheSameAlbumIdTakesNoCopy_data()
{
    QTest::addColumn<bool>("list"); // pinned: the list with s0, not the album
    QTest::addColumn<bool>("recordings");
    QTest::newRow("the album is pinned, with recording ids") << false << true;
    QTest::newRow("the album is pinned, with none") << false << false;
    QTest::newRow("a list is pinned, with recording ids") << true << true;
    QTest::newRow("a list is pinned, with none") << true << false;
}
void RemotePinsR5Test::anotherReleaseUnderTheSameAlbumIdTakesNoCopy()
{
    // Navidrome puts both releases of a0 under one album id. The second comes in the very sync in which the drive of the first is away.
    // It is fetched beside; the copies of the first stay, are given, and nothing is fetched when its drive is back.
    QFETCH(bool, list);
    QFETCH(bool, recordings);
    Rig r;
    QVERIFY(r.start());
    if (recordings)
        for (int i = 0; i < 6; ++i)
            r.fake.songs[i].mbid = s(u"r%1").arg(i);
    QVERIFY(r.syncAndTell());
    QList<FakeSubsonic::Song> first = r.fake.songs.mid(0, 3), second = first;
    const QList<FakeSubsonic::Song> rest = r.fake.songs.mid(3);
    for (int i = 0; i < 3; ++i) {
        second[i].id = s(u"y%1").arg(i);
        second[i].audio = QByteArray(80000 + i, 'y');
        second[i].size = second[i].audio.size();
    }
    const int kept = list ? 1 : 3; // of the first release
    if (list) {
        QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1"))); // s0 and s4
        QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    } else {
        QVERIFY(pinnedWhole(r));
    }
    const int fetched = r.streams();
    r.fake.songs = second + rest;
    if (list)
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"y0"), s(u"s4") });
    QVERIFY(r.syncAndTell());
    QVERIFY(!r.last.removalsHeld);
    for (int i = 0; i < kept; ++i) {
        QTRY_COMPARE(r.copyOf(second.at(i).id), second.at(i).audio);
        QCOMPARE(r.copyOf(first.at(i).id), first.at(i).audio);
    }
    r.fake.songs = first + second + rest;
    if (list)
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"s0"), s(u"y0"), s(u"s4") });
    QVERIFY(r.syncAndTell());
    QTest::qWait(400);
    for (int i = 0; i < kept; ++i)
        QCOMPARE(r.copyOf(first.at(i).id), first.at(i).audio);
    QCOMPARE(r.streams(), fetched + kept);
}

void RemotePinsR5Test::aCountBelowZeroIsNone_data()
{
    QTest::addColumn<QString>("have");
    QTest::newRow("a little below") << s(u"-1000");
    QTest::newRow("as far as a number goes") << s(u"-9223372036854775807");
}
void RemotePinsR5Test::aCountBelowZeroIsNone()
{
    // kept.db says that s1 has fewer than no bytes, and its file is not there. With the cap just large enough it is fetched.
    QFETCH(QString, have);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    QVERIFY(QFile::remove(fileOf(r, s(u"s1"))));
    r.pins.reset();
    const QString list = r.kept() + s(u"/kept.db");
    QCOMPARE(sqlOn(list, s(u"UPDATE kept_songs SET have = %1 WHERE songId = 's1'").arg(have)), QStringList());
    r.make();
    r.pins->setCapBytes(183000);
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole(kAlbum));
    QCOMPARE(sqlOn(list, s(u"SELECT count(*) FROM kept_songs WHERE have < 0")), QStringList { s(u"0") });
}

void RemotePinsR5Test::aDamagedCopyMakesRoomForItself()
{
    // s1's file was cut short. It is not given, and the bytes it still takes do not keep the good one out: that takes its place.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    const QString file = fileOf(r, s(u"s1"));
    r.pins.reset();
    QVERIFY(QFile::resize(file, 50000));
    r.make();
    r.pins->setCapBytes(183000);
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole(kAlbum));
    QCOMPARE(r.in(r.files()).size(), 3);
}

void RemotePinsR5Test::aSongTheCapKeepsOutIsSaidAndComesWhenItIsRaised()
{
    // A copy that no list names takes some of the room, so the pin is taken and its last song does not fit. That is said, once a run;
    // and a larger cap brings the song with no sync.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(put(r.files() + s(u"/0123456789abcdef0123456789abcdef"), QByteArray(50000, 'o')));
    r.make();
    r.pins->setCapBytes(183000);
    r.pins->setServers({ r.server() });
    QSignalSpy said(r.pins.get(), &Pins::said);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1") }));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(said.first().at(0).toString(), s(u"n1"));
    QCOMPARE(said.first().at(1).toString(), kUsedUp);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(said.size(), 1);
    QVERIFY(!r.whole({ s(u"s2") }));
    r.pins->setCapBytes(233000);
    QTRY_VERIFY(r.whole(kAlbum));
}

void RemotePinsR5Test::aFolderThatStopsTheFetchesIsNamed_data()
{
    QTest::addColumn<bool>("own");
    QTest::addColumn<int>("mode"); // of files/
    QTest::newRow("a removed server's, shut") << false << 0;
    QTest::newRow("a removed server's: its names can be read, its files not") << false << 0600;
    QTest::newRow("the server's own, shut") << true << 0;
}
void RemotePinsR5Test::aFolderThatStopsTheFetchesIsNamed()
{
    // files/ cannot be listed, so nothing is fetched for any server. It is said once a run, with that folder; once it can be, the songs
    // come by themselves.
    if (::geteuid() == 0)
        QSKIP("the superuser can read every folder");
    QFETCH(bool, own);
    QFETCH(int, mode);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.mute(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const QString files = own ? r.files() : r.files(s(u"n2"));
    QVERIFY(QDir().mkpath(files));
    const QFile::Permissions was = QFile::permissions(files);
    QVERIFY(QFile::setPermissions(files, mode ? QFile::ReadOwner | QFile::WriteOwner : QFile::Permissions()));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server() });
    QTest::qWait(1200); // some waits
    const int asked = r.streams();
    const QList<QList<QVariant>> words = said;
    QVERIFY(QFile::setPermissions(files, was));
    QCOMPARE(asked, 3); // n2's
    QCOMPARE(words.size(), 1);
    QCOMPARE(words.first().at(0).toString(), s(u"n1"));
    QCOMPARE(words.first().at(1).toString(), s(u"Pinned songs are not being fetched. The room the kept songs take could not be read: ") + files);
    QTRY_VERIFY(r.whole(kAlbum));
}

QTEST_GUILESS_MAIN(RemotePinsR5Test)
#include "tst_remote_pins_r5.moc"
