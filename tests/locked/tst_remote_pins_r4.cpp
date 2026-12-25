// LOCKED ACCEPTANCE TEST (N-9b1 round 4: whose catalogue it is, what moves a pin, and a list that cannot be read). Written by
// the planner, not the builder; the first five functions are the reviewer's. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PIN, RM-STORE, RM-SYNC). Every request goes to the fake.
#pragma GCC diagnostic ignored "-Wunused-function" // the rig is shared, and not all of it is used here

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

class RemotePinsR4Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
        QVERIFY(askBeforeEveryStatement());
    }
    void anotherServersCatalogueMovesNoPin_data();
    void anotherServersCatalogueMovesNoPin();
    void aServerWhoseEveryPassIsHeldGetsItsOwnCatalogue();
    void anotherReleaseOfTheNameIsNotTheAlbum();
    void anUnreadListHoldsNoIdBack_data();
    void anUnreadListHoldsNoIdBack();
    void whatWasNotCountedDoesNotPassTheCap();
    void cleanup();
    void aFileWithNoAddressIsItsOwn();
    void aHeldPassMovesNoPin();
    void aListsSongIsNotAnotherReleases_data();
    void aListsSongIsNotAnotherReleases();
    void aPinIsNotMarkedGoneWithoutProof_data();
    void aPinIsNotMarkedGoneWithoutProof();
    void theCatalogueIsReadInOneState();
    void aLookThatFailsIsNoNews();
    void nothingIsStoredInAListThatSaysNothing();
    void aListThatLacksATableIsNotUsed_data();
    void aListThatLacksATableIsNotUsed();
    void aListThatIsFreeAgainIsLookedOver();
    void aHeldFileIsNotWaitedForLong();
    void theWordsNameTheListThatCannotBeRead();
    void anotherServersListHoldsNoFetchUp_data();
    void anotherServersListHoldsNoFetchUp();
    void aHalfCopyAStopLeftHoldsNoFetchUp();
    void withTheRoomNotKnownNothingIsFetched();
};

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

void RemotePinsR4Test::anotherServersCatalogueMovesNoPin_data()
{
    QTest::addColumn<bool>("recordings");
    QTest::newRow("matched by the recording ids") << true;
    QTest::newRow("matched by album, disc, track and title") << false;
}
void RemotePinsR4Test::anotherServersCatalogueMovesNoPin()
{
    // The settings were reset with the data kept: n1 is n2's server now, and n1/remote.db is still the other's. A sync that breaks
    // off is no news: the pin stays a0's, no new pin is taken from that catalogue, and after the next whole sync every copy is the
    // one it was, with nothing fetched.
    QFETCH(bool, recordings);
    Rig r;
    QVERIFY(r.start());
    const Two two = twoReleases(r, recordings);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QVERIFY(pinnedWhole(r));
    r.pins.reset();
    shows(r, two.theirs, two.theirAlbums);
    QVERIFY(r.sync());
    QCOMPARE(sqlOn(r.remoteData() + s(u"/n1/remote.db"), s(u"UPDATE catalogue_for SET address = 'http://127.0.0.1:1'")), QStringList());
    shows(r, two.here, two.hereAlbums);
    r.make();
    r.pins->setServers({ r.server() });
    r.fake.scanning = true;
    QVERIFY(!r.syncAndTell());
    r.fake.scanning = false;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QTest::qWait(300);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    QVERIFY(r.syncAndTell());
    QTest::qWait(500);
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), two.here[i].audio);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR4Test::aServerWhoseEveryPassIsHeldGetsItsOwnCatalogue()
{
    // RM-SYNC: who sees only part of Navidrome's libraries has every pass held. Over another server's catalogue the songs read are
    // all there is afterwards, under this address, and pins are taken; the plays that wait in the file are as they were.
    Rig r;
    QVERIFY(r.start());
    const QString file = r.remoteData() + s(u"/n1/remote.db");
    for (const char16_t *text : { u"UPDATE catalogue_for SET address = 'http://127.0.0.1:1'", u"UPDATE songs SET id = 'x' || id", u"UPDATE albums SET id = 'x' || id",
             u"CREATE TABLE pending (seq INTEGER PRIMARY KEY, songId TEXT, timeMs INTEGER, kind INTEGER, mbid TEXT)", u"INSERT INTO pending VALUES (7, 'xs1', 1797700000000, 0, NULL)" })
        QCOMPARE(sqlOn(file, s(text)), QStringList());
    r.fake.songs.append(r.fake.songs.last()); // a song shown twice: fewer are read than counted
    QVERIFY(r.syncAndTell());
    QVERIFY(r.last.removalsHeld);
    QCOMPARE(markOf(r), r.fake.url().toString());
    QCOMPARE(sqlOn(file, s(u"SELECT id FROM songs ORDER BY id")), (QStringList { s(u"s0"), s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4"), s(u"s5") }));
    QCOMPARE(sqlOn(file, s(u"SELECT seq || songId || timeMs FROM pending")), QStringList { s(u"7xs11797700000000") });
    QVERIFY(pinnedWhole(r));
    // and one more held pass takes nothing away: the file is its own now
    r.fake.songs.removeAt(1);
    r.fake.songs.append(r.fake.songs.last());
    QVERIFY(r.syncAndTell());
    QVERIFY(r.last.removalsHeld);
    QCOMPARE(sqlOn(file, s(u"SELECT COUNT(*) FROM songs")), QStringList { s(u"6") });
    QVERIFY(r.whole(kAlbum));
}

void RemotePinsR4Test::anotherReleaseOfTheNameIsNotTheAlbum()
{
    // One server, two releases of one name with the same recordings; the pinned one's drive is not mounted there for a while.
    Rig r;
    QVERIFY(r.start());
    const Two two = twoReleases(r, true);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QVERIFY(pinnedWhole(r));
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeFirst();
    QVERIFY(r.syncAndTell());
    QTest::qWait(500);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    QVERIFY(r.pins->pins(s(u"n1")).first().gone);
    shows(r, two.here, two.hereAlbums);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), two.here[i].audio);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR4Test::anUnreadListHoldsNoIdBack_data()
{
    QTest::addColumn<bool>("removed");
    QTest::newRow("a removed server's: its files are counted, and pins are taken") << true;
    QTest::newRow("a server's of the settings: no pin is taken") << false;
}
void RemotePinsR4Test::anUnreadListHoldsNoIdBack()
{
    // n2's kept.db is damaged. Every id of n1 changed, and its copies are given by the new ones all the same.
    QFETCH(bool, removed);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QVERIFY(pinnedWhole(r));
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    r.make();
    r.pins->setCapBytes(183000 + 192000 + 192000 - 1);
    QVERIFY(put(r.kept(s(u"n2")) + s(u"/kept.db"), QByteArray(9000, 'x')));
    r.pins->setServers(removed ? QList<Server> { r.server() } : QList<Server> { r.server(), r.server(s(u"n2")) });
    for (FakeSubsonic::Song &song : r.fake.songs)
        song.id = u'x' + song.id;
    r.fake.playlists[0].songIds = { s(u"xs0") };
    QVERIFY(r.syncAndTell());
    QVERIFY(r.whole({ s(u"xs0"), s(u"xs1"), s(u"xs2") }));
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1"))); // a byte too much, or not known
    r.pins->setCapBytes(183000 + 192000 + 192000);
    QCOMPARE(r.pins->pin(s(u"n1"), Album, s(u"a1")), removed);
    QCOMPARE(r.pins->bytesHeld(), removed ? qint64(183000 + 192000) : qint64(0));
}

void RemotePinsR4Test::whatWasNotCountedDoesNotPassTheCap()
{
    // n2's album was pinned and not fetched when n2 was removed, and its list cannot be read: only files are counted, and n1 takes
    // the room. The list is readable again and n2 is back: what does not fit any more is not fetched until there is room.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setCapBytes(400000);
    r.pins->setServers({ r.server(), r.mute(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a0")));
    const QString list = r.kept(s(u"n2")) + s(u"/kept.db");
    QFile f(list);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray good = f.readAll();
    QVERIFY(put(list, QByteArray(9000, 'x')));
    r.pins->setServers({ r.server() });
    QVERIFY(pinnedWhole(r));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QTRY_VERIFY(r.whole(kOther));
    QVERIFY(put(list, good));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QTest::qWait(1000);
    QCOMPARE(r.pins->bytesHeld(), qint64(375000));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kAlbum));
    QCOMPARE(r.pins->bytesHeld(), qint64(375000));
}

namespace {

const QString kRoom = QStringLiteral("The room the kept songs take could not be read: ");

// Another program holds the file whole.
struct Whole {
    QString name;
    bool ok = false;
    explicit Whole(const QString &path)
        : name(s(u"whole ") + path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), name);
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(s(u"BEGIN EXCLUSIVE"));
    }
    ~Whole()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            QSqlQuery(db).exec(s(u"ROLLBACK"));
            db.close();
        }
        QSqlDatabase::removeDatabase(name);
    }
};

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

// The next pass reads fewer songs than the server counts: it holds its removals.
void oneShownTwice(Rig &r)
{
    r.fake.songs.append(r.fake.songs.last());
}

}

void RemotePinsR4Test::cleanup()
{
    refuse = nullptr;
}

void RemotePinsR4Test::aFileWithNoAddressIsItsOwn()
{
    // A remote.db from before the address was kept. The first pass after it is held (a0's drive is away): his songs stay in the
    // window, the file has its address, and pins are taken.
    Rig r;
    QVERIFY(r.start());
    QCOMPARE(sqlOn(catalogueOf(r), s(u"DROP TABLE catalogue_for")), QStringList());
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0"))); // no sync has said whose it is
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeFirst();
    oneShownTwice(r);
    QVERIFY(r.syncAndTell());
    QVERIFY(r.last.removalsHeld);
    QCOMPARE(sqlOn(catalogueOf(r), s(u"SELECT COUNT(*) FROM songs")), QStringList { s(u"6") });
    QCOMPARE(markOf(r), r.fake.url().toString());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QTRY_VERIFY(r.whole(kOther));
}

void RemotePinsR4Test::aHeldPassMovesNoPin()
{
    // A remote.db with no address that was another server's: the same files under ids of its own. The first pass is held, a0's drive
    // being away, so those songs stay beside this server's. The pin does not go to them: here such an id is another song's.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    const QList<FakeSubsonic::Song> all = r.fake.songs;
    const QList<FakeSubsonic::Album> albums = r.fake.albums;
    for (const char16_t *text : { u"DROP TABLE catalogue_for", u"UPDATE songs SET id = 'x' || id, albumId = 'x' || albumId WHERE albumId = 'a0'",
             u"UPDATE albums SET id = 'x' || id WHERE id = 'a0'" })
        QCOMPARE(sqlOn(catalogueOf(r), s(text)), QStringList());
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeFirst();
    oneShownTwice(r);
    QVERIFY(r.syncAndTell());
    QVERIFY(r.last.removalsHeld);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
    QVERIFY(r.whole(kAlbum));
    r.fake.songs = all;
    r.fake.albums = albums;
    FakeSubsonic::Song other = all.at(3); // of a1
    other.id = s(u"xs0");
    other.title = s(u"Another");
    other.track = 9;
    other.audio = QByteArray(90000, 'q');
    other.size = 90000;
    r.fake.songs.append(other);
    QVERIFY(r.syncAndTell());
    QTest::qWait(500);
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i)), all.at(i).audio);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR4Test::aListsSongIsNotAnotherReleases_data()
{
    QTest::addColumn<bool>("album");
    QTest::addColumn<int>("size"); // of the other release's song
    QTest::newRow("another file: the list alone is pinned") << false << 80000;
    QTest::newRow("the very same file: the album is pinned too, and holds only its own") << true << 60000;
}
void RemotePinsR4Test::aListsSongIsNotAnotherReleases()
{
    // s0's drive is away on the server, and someone puts the same recording of another release into the list. s0's copy stays s0's,
    // the other is fetched beside it, and when s0 is back nothing more is.
    QFETCH(bool, album);
    QFETCH(int, size);
    Rig r;
    QVERIFY(r.start());
    r.fake.songs[0].mbid = s(u"r0");
    FakeSubsonic::Song other = r.fake.songs.first();
    other.id = s(u"y0");
    other.albumId = s(u"aY");
    other.audio = QByteArray(size, 'y');
    other.size = size;
    r.fake.songs.append(other);
    FakeSubsonic::Album second = r.fake.albums.first();
    second.id = s(u"aY");
    r.fake.albums.append(second);
    QVERIFY(r.syncAndTell());
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    if (album)
        QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    if (album)
        QTRY_VERIFY(r.whole(kAlbum));
    const int fetched = r.streams();
    const FakeSubsonic::Song away = r.fake.songs.takeFirst();
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"y0"), s(u"s4") });
    QVERIFY(r.syncAndTell());
    QTRY_COMPARE(r.copyOf(s(u"y0")), other.audio);
    QCOMPARE(r.copyOf(s(u"s0")), away.audio);
    r.fake.songs.prepend(away);
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s0"), s(u"y0"), s(u"s4") });
    QVERIFY(r.syncAndTell());
    QTest::qWait(400);
    QCOMPARE(r.copyOf(s(u"s0")), away.audio);
    QCOMPARE(r.copyOf(s(u"y0")), other.audio);
    QCOMPARE(r.streams(), fetched + 1);
}

void RemotePinsR4Test::aPinIsNotMarkedGoneWithoutProof_data()
{
    QTest::addColumn<bool>("completed");
    QTest::addColumn<bool>("held");
    QTest::newRow("a sync that did not complete") << false << false;
    QTest::newRow("a sync that held its removals") << true << true;
}
void RemotePinsR4Test::aPinIsNotMarkedGoneWithoutProof()
{
    // The album and the list are not in the catalogue, and the report does not prove that they went.
    QFETCH(bool, completed);
    QFETCH(bool, held);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s4") }));
    QVERIFY(r.sync());
    for (const char16_t *text : { u"DELETE FROM albums WHERE id = 'a0'", u"DELETE FROM songs WHERE albumId = 'a0'", u"DELETE FROM playlists", u"DELETE FROM playlist_songs" })
        QCOMPARE(sqlOn(catalogueOf(r), s(text)), QStringList());
    SyncReport report = r.last;
    report.completed = completed;
    report.removalsHeld = held;
    r.pins->catalogueSynced(s(u"n1"), report);
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 2);
    for (const Pins::Pinned &pin : r.pins->pins(s(u"n1")))
        QVERIFY2(!pin.gone, qPrintable(pin.id));
    r.pins->catalogueSynced(s(u"n1"), r.last); // with the proof
    for (const Pins::Pinned &pin : r.pins->pins(s(u"n1")))
        QVERIFY2(pin.gone, qPrintable(pin.id));
    QVERIFY(r.whole(kAlbum) && r.whole({ s(u"s4") }));
}

void RemotePinsR4Test::theCatalogueIsReadInOneState()
{
    // s4 leaves the server, and so the list, in one write of another program's, between two reads of one look. Read half before and half
    // after, s4 would be on the server and in no list: taken out of it, and its copy removed.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    QVERIFY(r.sync());
    bool songsRead = false, tried = false;
    const QStringList leaves { s(u"DELETE FROM songs WHERE id = 's4'"), s(u"DELETE FROM playlist_songs WHERE songId = 's4'") };
    refuse = [&](int action, const QByteArray &a, const QByteArray &) {
        if (tried || action != kRead)
            return false;
        songsRead = songsRead || a == "songs";
        if (songsRead && a == "playlist_songs") {
            tried = true; // first: the write below asks here too
            writeNow(catalogueOf(r), leaves);
        }
        return false;
    };
    r.pins->catalogueSynced(s(u"n1"), r.last);
    refuse = nullptr;
    QVERIFY(tried);
    QVERIFY(r.whole({ s(u"s0"), s(u"s4") }));
}

void RemotePinsR4Test::aLookThatFailsIsNoNews()
{
    // Every song has a new id. In the look after the sync the first question to a file is refused, once; in the next round the second;
    // and so on through all of them. No song is said to have left, every copy is given by its old id or its new one, and after the
    // next sync by its new one, with nothing fetched.
    int asked = 0;
    for (int nth = 1; nth == 1 || asked >= nth - 1; ++nth) {
        const QByteArray at = "look " + QByteArray::number(nth);
        QVERIFY2(nth < 300, "the looks have no end");
        Rig r;
        QVERIFY(r.start());
        QVERIFY(pinnedWhole(r));
        QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
        QVERIFY(QTest::qWaitFor([&r] { return r.whole({ s(u"s4") }); }, 10000));
        QSignalSpy said(r.pins.get(), &Pins::said);
        for (FakeSubsonic::Song &song : r.fake.songs)
            song.id = u'x' + song.id;
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"xs0"), s(u"xs4") });
        QVERIFY(r.sync());
        asked = 0;
        refuse = [&asked, nth](int action, const QByteArray &, const QByteArray &) { return action == kSelect && ++asked == nth; };
        r.pins->catalogueSynced(s(u"n1"), r.last);
        refuse = nullptr;
        for (const QList<QVariant> &each : std::as_const(said))
            QVERIFY2(!each.at(1).toString().contains(s(u"no longer on the server")), at.constData());
        for (const QString &id : { s(u"s0"), s(u"s1"), s(u"s2"), s(u"s4") })
            QVERIFY2(r.whole({ id }) || r.whole({ u'x' + id }), (at + ": " + id.toUtf8()).constData());
        r.pins->catalogueSynced(s(u"n1"), r.last);
        QVERIFY2(r.whole({ s(u"xs0"), s(u"xs1"), s(u"xs2"), s(u"xs4") }), at.constData());
        QTest::qWait(30);
        QVERIFY2(r.streams() == 4, at.constData());
    }
    QVERIFY2(asked > 10, qPrintable(QString::number(asked)));
    qInfo("%d looks", asked);
}

void RemotePinsR4Test::nothingIsStoredInAListThatSaysNothing()
{
    // The list becomes another address's while the song comes: the song is not kept, and nothing is written there.
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({ r.mute() });
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const QString list = r.kept() + s(u"/kept.db");
    bool changed = false;
    r.fake.streamAs = [&](const FakeSubsonic::Request &) {
        if (!changed)
            changed = writeNow(list, { s(u"UPDATE kept_for SET address = 'http://127.0.0.1:1'") });
        return 0;
    };
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server() });
    QTRY_COMPARE(said.size(), 1);
    QVERIFY(changed);
    QTest::qWait(500);
    QCOMPARE(sqlOn(list, s(u"SELECT COUNT(*) FROM kept_songs WHERE have > 0")), QStringList { s(u"0") });
    QCOMPARE(r.in(r.files()), QStringList());
    QCOMPARE(r.streams(), 1);
}

void RemotePinsR4Test::aListThatLacksATableIsNotUsed_data()
{
    QTest::addColumn<QString>("table");
    for (const char16_t *table : { u"kept_pins", u"kept_members", u"kept_songs", u"kept_for" })
        QTest::newRow(qPrintable(s(table))) << s(table);
}
void RemotePinsR4Test::aListThatLacksATableIsNotUsed()
{
    // A table that is not there is damage, and is not made anew over the copies.
    QFETCH(QString, table);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins.reset();
    const QString list = r.kept() + s(u"/kept.db");
    const QStringList copies = r.in(r.files());
    QCOMPARE(sqlOn(list, s(u"DROP TABLE ") + table), QStringList());
    r.make();
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server() });
    QTRY_COMPARE(said.size(), 1);
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(sqlOn(list, s(u"SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name LIKE 'kept%'")), QStringList { s(u"3") });
    QCOMPARE(r.in(r.files()), copies);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR4Test::aListThatIsFreeAgainIsLookedOver()
{
    // kept.db is held at the start. s1's file is whole, and the table does not say so (a stop between the two). Free again, what a
    // start does is done: s1 is given, though the server is away and nothing can be fetched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins.reset();
    const QString list = r.kept() + s(u"/kept.db");
    QCOMPARE(sqlOn(list, s(u"UPDATE kept_songs SET have = 0 WHERE songId = 's1'")), QStringList());
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    r.make();
    {
        const Whole held(list);
        QVERIFY(held.ok);
        r.pins->setServers({ r.server() });
        QTest::qWait(300);
        QVERIFY(!r.whole({ s(u"s1") }));
    }
    QTRY_VERIFY_WITH_TIMEOUT(r.whole(kAlbum), 10000);
}

void RemotePinsR4Test::aHeldFileIsNotWaitedForLong()
{
    // The audio side asks for a copy: with the list held it is answered soon, and the stream is taken. The window's thread waits for a
    // held catalogue once, not at each read.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    QElapsedTimer t;
    {
        const Whole held(r.kept() + s(u"/kept.db"));
        QVERIFY(held.ok);
        t.start();
        QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
        QVERIFY2(t.elapsed() < 300, qPrintable(QString::number(t.elapsed())));
    }
    QVERIFY(r.whole(kAlbum));
    QVERIFY(r.sync());
    {
        const Whole held(catalogueOf(r));
        QVERIFY(held.ok);
        t.restart();
        r.pins->catalogueSynced(s(u"n1"), r.last);
        QVERIFY2(t.elapsed() < 1200, qPrintable(QString::number(t.elapsed())));
        t.restart();
        QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1")));
        QVERIFY2(t.elapsed() < 1200, qPrintable(QString::number(t.elapsed())));
    }
    QVERIFY(r.whole(kAlbum));
}

void RemotePinsR4Test::theWordsNameTheListThatCannotBeRead()
{
    // Of a server in the settings: its host. Of a removed one: the folder, when its files cannot be counted either. A sync that
    // could not take a new song on says so once.
    if (::geteuid() == 0)
        QSKIP("the superuser can read every folder");
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    r.make();
    QVERIFY(put(r.kept(s(u"n2")) + s(u"/kept.db"), QByteArray(9000, 'x')));
    r.pins->setServers({ r.server(), r.mute(s(u"n2")) });
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1"), &error));
    QCOMPARE(error, kRoom + s(u"127.0.0.1"));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s0"), s(u"s4"), s(u"s2") });
    QVERIFY(r.syncAndTell());
    QVERIFY(r.syncAndTell());
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(0).toString(), s(u"n1"));
    QCOMPARE(said.first().at(1).toString(), s(u"New songs are not kept. ") + kRoom + s(u"127.0.0.1"));
    r.pins->setServers({ r.server() });
    const QString files = r.files(s(u"n2"));
    const QFile::Permissions was = QFile::permissions(files);
    QVERIFY(QFile::setPermissions(files, {}));
    const bool taken = r.pins->pin(s(u"n1"), Album, s(u"a1"), &error);
    QVERIFY(QFile::setPermissions(files, was));
    QVERIFY(!taken);
    QCOMPARE(error, kRoom + files);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1"), &error)); // its files can be counted
}

void RemotePinsR4Test::anotherServersListHoldsNoFetchUp_data()
{
    QTest::addColumn<bool>("held");
    QTest::newRow("a removed server's, held by another program") << true;
    QTest::newRow("one of the settings, damaged") << false;
}
void RemotePinsR4Test::anotherServersListHoldsNoFetchUp()
{
    // Before a fetch the cap is held to by the files alone: n2's list is not waited for, and n1's pinned songs come.
    QFETCH(bool, held);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.mute(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const QString list = r.kept(s(u"n2")) + s(u"/kept.db");
    std::unique_ptr<Whole> whole;
    if (held) {
        whole = std::make_unique<Whole>(list);
        QVERIFY(whole->ok);
    } else {
        QVERIFY(put(list, QByteArray(9000, 'x')));
    }
    qint64 longest = 0;
    QElapsedTimer pass;
    QTimer beat; // how long the thread stood still
    QObject::connect(&beat, &QTimer::timeout, &beat, [&] {
        longest = std::max(longest, pass.elapsed());
        pass.restart();
    });
    pass.start();
    beat.start(5);
    r.pins->setServers(held ? QList<Server> { r.server() } : QList<Server> { r.server(), r.mute(s(u"n2")) });
    QTRY_VERIFY(r.whole(kAlbum));
    longest = std::max(longest, pass.elapsed());
    beat.stop();
    if (held)
        QVERIFY2(longest < 300, qPrintable(QString::number(longest)));
}

void RemotePinsR4Test::aHalfCopyAStopLeftHoldsNoFetchUp()
{
    // A stop in the middle of s2 left its half copy. With the cap just large enough, s2 is fetched all the same.
    Rig r;
    QVERIFY(r.start());
    r.pins->setCapBytes(183000);
    r.fake.streamAs = [](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == s(u"s2") ? 3 : 0; };
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1") }));
    const QString list = r.kept() + s(u"/kept.db");
    QTRY_VERIFY(!sqlOn(list, s(u"SELECT next FROM kept_songs WHERE songId = 's2'")).value(0).isEmpty());
    const QString next = sqlOn(list, s(u"SELECT next FROM kept_songs WHERE songId = 's2'")).first();
    r.pins.reset();
    QVERIFY(put(r.files() + u'/' + next + s(u".part"), QByteArray(50000, 'c')));
    r.fake.streamAs = nullptr;
    r.make();
    r.pins->setCapBytes(183000);
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole(kAlbum));
    QCOMPARE(r.in(r.files()).size(), 3);
}

void RemotePinsR4Test::withTheRoomNotKnownNothingIsFetched()
{
    // A removed server's files/ cannot be listed: the cap could be passed. Nothing is fetched, and when it can be listed again the
    // songs come by themselves, with no sync.
    if (::geteuid() == 0)
        QSKIP("the superuser can read every folder");
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.mute(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const QString files = r.files(s(u"n2"));
    const QFile::Permissions was = QFile::permissions(files);
    QVERIFY(QFile::setPermissions(files, {}));
    r.pins->setServers({ r.server() });
    QTest::qWait(1000);
    const int asked = r.streams();
    QVERIFY(QFile::setPermissions(files, was));
    QCOMPARE(asked, 3); // n2's
    QTRY_VERIFY(r.whole(kAlbum));
}

QTEST_GUILESS_MAIN(RemotePinsR4Test)
#include "tst_remote_pins_r4.moc"
