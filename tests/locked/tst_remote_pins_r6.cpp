// LOCKED ACCEPTANCE TEST (N-9b1 round 6: a copy that cannot be found just now is not one that never was). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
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

namespace {

// The second release of a0's songs, under the same album id: y0 to y2, other files.
QList<FakeSubsonic::Song> secondRelease(const Rig &r)
{
    QList<FakeSubsonic::Song> out = r.fake.songs.mid(0, 3);
    for (int i = 0; i < 3; ++i) {
        out[i].id = s(u"y%1").arg(i);
        out[i].audio = QByteArray(80000 + i, 'y');
        out[i].size = out[i].audio.size();
    }
    return out;
}

void recordingIds(Rig &r)
{
    for (int i = 0; i < 6; ++i)
        r.fake.songs[i].mbid = s(u"r%1").arg(i);
}

// n1's files/ goes away (its drive is not mounted, the folder was moved), and comes back in the place of what was made meanwhile.
struct Away {
    QString files, aside;
    explicit Away(const Rig &r)
        : files(r.files())
        , aside(files + s(u"-aside"))
    {
    }
    bool go() const { return QDir().rename(files, aside); }
    bool back() const { return (!QFileInfo::exists(files) || QDir().rename(files, files + s(u"-new"))) && QDir().rename(aside, files); }
};

int fetchesOf(const Rig &r, const QString &id)
{
    int n = 0;
    for (const FakeSubsonic::Request &q : r.fake.requestsTo(s(u"stream")))
        n += q.query.queryItemValue(s(u"id")) == id ? 1 : 0;
    return n;
}

void startAgain(Rig &r)
{
    r.pins.reset();
    r.make();
    r.pins->setServers({ r.server() });
}

}

class RemotePinsR6Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aCopyThatIsAwayGoesToNoOtherRelease_data()
    {
        QTest::addColumn<bool>("list"); // pinned: the list with s0, not the album
        QTest::addColumn<bool>("recordings");
        QTest::addColumn<bool>("fetched"); // while files/ is away, into a new one
        for (const bool list : { false, true })
            for (const bool recordings : { true, false })
                for (const bool fetched : { false, true })
                    QTest::newRow(qPrintable(QStringLiteral("%1, %2, %3").arg(QLatin1String(list ? "a list" : "the album"), QLatin1String(recordings ? "with recording ids" : "with none"), QLatin1String(fetched ? "songs fetched meanwhile" : "nothing fetched meanwhile")))) << list << recordings << fetched;
    }
    void aCopyThatIsAwayGoesToNoOtherRelease()
    {
        // files/ is away while a sync comes in which the pinned songs are hidden and another release is in their place. The copies
        // are not to be found then, and they are not "none": when files/ is back they are the ones they were, and stay so when the
        // server shows both.
        QFETCH(bool, list);
        QFETCH(bool, recordings);
        QFETCH(bool, fetched);
        Rig r;
        QVERIFY(r.start());
        if (recordings)
            recordingIds(r);
        QVERIFY(r.syncAndTell());
        const QList<FakeSubsonic::Song> first = r.fake.songs.mid(0, 3), second = secondRelease(r), rest = r.fake.songs.mid(3);
        const int kept = list ? 1 : 3;
        if (list) {
            QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1"))); // s0 and s4
            QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
        } else {
            QVERIFY(pinnedWhole(r));
        }
        const Away away(r);
        QVERIFY(away.go());
        if (!fetched)
            r.fake.pre = [](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("stream") ? -503 : 0; };
        r.fake.songs = second + rest;
        if (list)
            r.fake.changeListElsewhere(s(u"pl1"), { s(u"y0"), s(u"s4") });
        QVERIFY(r.syncAndTell());
        QVERIFY(!r.last.removalsHeld);
        if (fetched)
            for (int i = 0; i < kept; ++i)
                QTRY_COMPARE(r.copyOf(second.at(i).id), second.at(i).audio);
        else
            QTest::qWait(300);
        r.pins.reset();
        r.fake.pre = nullptr;
        QVERIFY(away.back());
        const int before = fetchesOf(r, s(u"s0"));
        startAgain(r);
        QVERIFY(r.syncAndTell());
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
        QCOMPARE(fetchesOf(r, s(u"s0")), before);
    }

    void norWhenTheOtherReleaseComesASyncLater_data()
    {
        QTest::addColumn<bool>("recordings");
        QTest::newRow("with recording ids") << true;
        QTest::newRow("with none") << false;
    }
    void norWhenTheOtherReleaseComesASyncLater()
    {
        // The first sync only hides the songs, and something else is fetched, so there is a new files/. The second brings the other
        // release.
        QFETCH(bool, recordings);
        Rig r;
        QVERIFY(r.start());
        if (recordings)
            recordingIds(r);
        QVERIFY(r.syncAndTell());
        const QList<FakeSubsonic::Song> first = r.fake.songs.mid(0, 3), second = secondRelease(r), rest = r.fake.songs.mid(3);
        QVERIFY(pinnedWhole(r));
        QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
        QTRY_VERIFY(r.whole(kOther));
        const Away away(r);
        QVERIFY(away.go());
        r.fake.songs = rest;
        QVERIFY(r.syncAndTell());
        QVERIFY(!r.last.removalsHeld);
        QTRY_VERIFY(r.whole(kOther));
        QVERIFY(QFileInfo::exists(r.files()));
        r.fake.songs = second + rest;
        QVERIFY(r.syncAndTell());
        for (int i = 0; i < 3; ++i)
            QTRY_COMPARE(r.copyOf(second.at(i).id), second.at(i).audio);
        r.pins.reset();
        QVERIFY(away.back());
        startAgain(r);
        QVERIFY(r.syncAndTell());
        for (int i = 0; i < 3; ++i) {
            QTRY_COMPARE(r.copyOf(second.at(i).id), second.at(i).audio);
            QCOMPARE(r.copyOf(first.at(i).id), first.at(i).audio);
        }
    }

    void aCopyThatIsAwayStillFollowsItsOwnFile()
    {
        // (N-9b2) The other side: files/ is away for the sync in which every song gets a new id, the files as they were. The copies go
        // with their songs: when files/ is back they are given under the new ids, and none is fetched again.
        Rig r;
        QVERIFY(r.start());
        recordingIds(r);
        QVERIFY(r.syncAndTell());
        QVERIFY(pinnedWhole(r));
        const Away away(r);
        QVERIFY(away.go());
        r.fake.pre = [](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("stream") ? -503 : 0; };
        for (int i = 0; i < 6; ++i)
            r.fake.songs[i].id = u'x' + r.fake.songs[i].id;
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"xs0"), s(u"xs4") });
        QVERIFY(r.syncAndTell());
        QVERIFY(!r.last.removalsHeld);
        QTest::qWait(300);
        r.pins.reset();
        r.fake.pre = nullptr;
        QVERIFY(away.back());
        const int asked = r.streams();
        startAgain(r);
        QTRY_VERIFY(r.whole({ s(u"xs0"), s(u"xs1"), s(u"xs2") }));
        QVERIFY(r.syncAndTell());
        QTest::qWait(400);
        QCOMPARE(r.streams(), asked);
        QCOMPARE(r.in(r.files()).size(), 3);
    }

    void aCopyOfNoKnownSizeGoesToNoOther()
    {
        // As above, and kept.db does not say what size the copies should have. That is not "any size": when files/ and the songs are
        // back, each is the one it was, and none is fetched.
        Rig r;
        QVERIFY(r.start());
        recordingIds(r);
        QVERIFY(r.syncAndTell());
        const QList<FakeSubsonic::Song> first = r.fake.songs.mid(0, 3), second = secondRelease(r), rest = r.fake.songs.mid(3);
        QVERIFY(pinnedWhole(r));
        const int fetched = fetchesOf(r, s(u"s0"));
        r.pins.reset();
        const Away away(r);
        QVERIFY(away.go());
        QCOMPARE(sqlOn(r.kept() + s(u"/kept.db"), s(u"UPDATE kept_songs SET want = 0, have = 0")), QStringList());
        startAgain(r);
        r.fake.songs = second + rest;
        QVERIFY(r.syncAndTell());
        r.pins.reset();
        QVERIFY(away.back());
        startAgain(r);
        QVERIFY(r.syncAndTell());
        QTRY_VERIFY(r.whole({ s(u"y0"), s(u"y1"), s(u"y2") }));
        r.fake.songs = first + second + rest;
        QVERIFY(r.syncAndTell());
        QTest::qWait(400);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(r.copyOf(first.at(i).id), first.at(i).audio);
        QCOMPARE(fetchesOf(r, s(u"s0")), fetched);
    }

    void aFolderDeletedForGoodIsFetchedAgain_data()
    {
        QTest::addColumn<bool>("renumbered");
        QTest::addColumn<bool>("encoded");
        QTest::newRow("nothing changed on the server") << false << false;
        QTest::newRow("every song has a new id") << true << false;
        QTest::newRow("encoded anew in their places") << false << true;
        QTest::newRow("encoded anew, with new ids") << true << true;
    }
    void aFolderDeletedForGoodIsFetchedAgain()
    {
        // The other side: that the copies were named must not keep the songs from being fetched. files/ is gone for good, and every
        // song of the pin that the server has is there again after the next sync.
        QFETCH(bool, renumbered);
        QFETCH(bool, encoded);
        Rig r;
        QVERIFY(r.start());
        recordingIds(r);
        QVERIFY(r.syncAndTell());
        QVERIFY(pinnedWhole(r));
        QVERIFY(QDir(r.files()).removeRecursively());
        for (int i = 0; i < 6; ++i) {
            if (encoded)
                r.setAudio(i, 50000 + i, char('A' + i));
            if (renumbered)
                r.fake.songs[i].id = u'x' + r.fake.songs[i].id;
        }
        if (renumbered)
            r.fake.changeListElsewhere(s(u"pl1"), { s(u"xs0"), s(u"xs4") });
        QVERIFY(r.syncAndTell());
        QVERIFY(!r.last.removalsHeld);
        for (int i = 0; i < 3; ++i)
            QTRY_COMPARE(r.copyOf(r.fake.songs.at(i).id), r.fake.songs.at(i).audio);
    }
};

QTEST_GUILESS_MAIN(RemotePinsR6Test)
#include "tst_remote_pins_r6.moc"
