// LOCKED ACCEPTANCE TEST (N-9b1 round 3: pins and copies belong to an address; no news is no news). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PIN). It reads and changes kept_songs and kept_for by name. Every request goes to
// 127.0.0.1 (RM-ONLY).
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

#include <csignal>
#include <sys/resource.h>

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

class RemotePinsR3Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void theFolderOfAnAddressNeverChanges();
    void aServerWithItsKeyUnreadGivesItsCopies();
    void everyServerOfTheSettingsIsGiven();
    void anotherServerUnderAnOldNameHasNothingOfIt();
    void whatIsUnpinnedStaysUnpinnedUnderEveryName();
    void aCatalogueThatTellsNothingIsNoNews_data();
    void aCatalogueThatTellsNothingIsNoNews();
    void aHeldCatalogueStopsNoFetch();
    void aHeldListIsLookedAtAgain();
    void aDamagedListIsNeverBegunAnew_data();
    void aDamagedListIsNeverBegunAnew();
    void aCopyNoListNamesIsLeft();
    void aSongUnderAPinAgainMustFit();
    void aSongTooBigForTheDriveHoldsNoOtherServerBack();
    void anAnswerWithoutEndHoldsNoneBack_data();
    void anAnswerWithoutEndHoldsNoneBack();
    void aCopyOneByteShortIsFetchedAgain();
    void anOldNameIsNotForgotten();
};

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

// N-9b1 round 4: as if a sync of this address had stored the catalogue.
void storedBy(const Rig &r, const QString &key, const QString &address)
{
    QCOMPARE(sqlOn(r.remoteData() + u'/' + key + s(u"/remote.db"), s(u"UPDATE catalogue_for SET address = '%1'").arg(address)), QStringList());
}

// Another program holds a database: it can be neither read nor written.
struct Holder {
    explicit Holder(const QString &path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"holder"));
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(s(u"BEGIN EXCLUSIVE"));
    }
    ~Holder()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(s(u"holder"), false);
            QSqlQuery(db).exec(s(u"ROLLBACK"));
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"holder"));
    }
    bool ok = false;
};

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(none)");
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
const QString kUnread = QStringLiteral("The kept songs could not be read");
const QString kName = QStringLiteral("0123456789abcdef0123456789abcdef.flac"); // of the shape of ours

bool pinnedWhole(Rig &r)
{
    return r.pins->pin(s(u"n1"), Album, s(u"a0")) && QTest::qWaitFor([&r] { return r.whole(kAlbum); }, 10000);
}

}

void RemotePinsR3Test::theFolderOfAnAddressNeverChanges()
{
    // RM-PIN, where: the SHA-256 of "https://music.example.org:443/navidrome", written out (sha256sum). However the address is
    // written, it is that folder. (Nothing is asked of it: it has no key, and RM-ONLY refuses it.)
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({ { s(u"n1"), QUrl(s(u"https://music.example.org/navidrome")), QString() } });
    storedBy(r, s(u"n1"), s(u"https://music.example.org:443/navidrome"));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(QFileInfo(r.remoteData() + s(u"/kept/fce2f0165e261e3bfefe91a056a50369ace3de18abbe7e341f1fb08dcf856ba4/kept.db")).isFile());
    r.pins->setServers({ { s(u"n7"), QUrl(s(u"HTTPS://Music.Example.ORG:443/navidrome/")), QString() } });
    QCOMPARE(r.pins->pins(s(u"n7")).size(), 1);
    for (const char16_t *other : { u"http://music.example.org/navidrome", u"https://music.example.org:444/navidrome", u"https://music.example.org/Navidrome", u"https://music.example.org" }) {
        r.pins->setServers({ { s(u"n7"), QUrl(s(other)), QString() } });
        QVERIFY(r.pins->pins(s(u"n7")).isEmpty());
    }
    QCOMPARE(r.in(r.remoteData() + s(u"/kept")).size(), 1);
}

void RemotePinsR3Test::aServerWithItsKeyUnreadGivesItsCopies()
{
    // RM-PIN, servers: a locked keyring at the start. Nothing is asked; the pins are shown and the copies given; a pin is
    // taken. When the key is there the rest is fetched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.make();
    r.pins->setServers({ r.mute() });
    QVERIFY(r.whole(kAlbum));
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QTest::qWait(500);
    QCOMPARE(r.streams(), 3);
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole(kOther));
    QCOMPARE(r.streams(), 6);
}

void RemotePinsR3Test::everyServerOfTheSettingsIsGiven()
{
    // ServerList::everyServer: in the order added, one whose key cannot be read with an empty one.
    QTemporaryDir dir;
    QSettings settings(dir.path() + s(u"/linuxbee.conf"), QSettings::IniFormat);
    MemoryKeyStore keys;
    ServerList list(&settings, &keys);
    QVERIFY(list.everyServer().isEmpty());
    ServerEntry one, two;
    QCOMPARE(list.add(QUrl(s(u"https://one.example.org")), s(u"key-one"), &one), QString());
    QCOMPARE(list.add(QUrl(s(u"https://two.example.org/music")), s(u"key-two"), &two), QString());
    const auto told = [&list] {
        QStringList all;
        for (const Server &server : list.everyServer())
            all.append(server.key + u'|' + server.address.toString() + u'|' + server.apiKey);
        return all;
    };
    QCOMPARE(told(), (QStringList { s(u"n1|https://one.example.org|key-one"), s(u"n2|https://two.example.org/music|key-two") }));
    keys.secrets.remove(one.keyringEntry);
    QCOMPARE(told(), (QStringList { s(u"n1|https://one.example.org|"), s(u"n2|https://two.example.org/music|key-two") }));
    keys.unavailable = s(u"locked");
    QCOMPARE(told(), (QStringList { s(u"n1|https://one.example.org|"), s(u"n2|https://two.example.org/music|") }));
    keys.unavailable.clear();
    QCOMPARE(list.remove(s(u"n1")), QString());
    QCOMPARE(told(), QStringList { s(u"n2|https://two.example.org/music|key-two") });
}

void RemotePinsR3Test::anotherServerUnderAnOldNameHasNothingOfIt()
{
    // The settings are reset, the data kept: n1 is another server now, and the first one is n2.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins->setServers({ r.again(s(u"n2"), s(u"n1")) });
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1"))); // the catalogue is the first one's still
    storedBy(r, s(u"n1"), r.fake.url().toString() + s(u"/n2"));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
    QTRY_VERIFY(r.whole(kOther));
    r.pins->setServers({ r.again(s(u"n2"), s(u"n1")), r.again(s(u"n1"), s(u"n2")) });
    QVERIFY(wholeAt(r, s(u"n2"), kAlbum));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s3"), s(u"n2"))).isEmpty());
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a1"));
    QCOMPARE(r.pins->pins(s(u"n2")).first().id, s(u"a0"));
    QTest::qWait(300);
    QCOMPARE(r.streams(), 6);
}

void RemotePinsR3Test::whatIsUnpinnedStaysUnpinnedUnderEveryName()
{
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins->setServers({ r.again(s(u"n1"), s(u"n2")) });
    r.pins->unpin(s(u"n2"), Album, s(u"a0"));
    QVERIFY(r.in(r.files()).isEmpty());
    for (const char16_t *name : { u"n3", u"n1", u"n2" }) {
        r.pins->setServers({});
        r.pins->setServers({ r.again(s(u"n1"), s(name)) });
        QVERIFY(r.pins->pins(s(name)).isEmpty());
    }
    QTest::qWait(300);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
}

void RemotePinsR3Test::aCatalogueThatTellsNothingIsNoNews_data()
{
    QTest::addColumn<int>("how");
    QTest::newRow("held by another program") << 0;
    QTest::newRow("it holds no song") << 1;
    QTest::newRow("it is not there") << 2;
}
void RemotePinsR3Test::aCatalogueThatTellsNothingIsNoNews()
{
    // RM-PIN: the report says a whole sync of many songs, and the catalogue says nothing. Nothing is marked, said or
    // removed; the copies are given at once meanwhile.
    QFETCH(int, how);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s4") }));
    const QString path = r.remoteData() + s(u"/n1/remote.db");
    QSignalSpy said(r.pins.get(), &Pins::said);
    std::unique_ptr<Holder> held;
    if (how == 0) {
        held = std::make_unique<Holder>(path);
        QVERIFY(held->ok);
    } else if (how == 1) {
        for (const char16_t *table : { u"songs", u"albums", u"playlists", u"playlist_songs" })
            QCOMPARE(sqlOn(path, s(u"DELETE FROM ") + s(table)), QStringList());
    } else {
        QVERIFY(QFile::remove(path));
    }
    r.pins->catalogueSynced(s(u"n1"), r.last);
    QElapsedTimer t;
    t.start();
    QVERIFY(r.whole(kAlbum));
    const auto pins = r.pins->pins(s(u"n1"));
    QVERIFY2(t.elapsed() < 1000, "the copies are looked for in the catalogue");
    QCOMPARE(pins.size(), 2);
    for (const Pins::Pinned &one : pins)
        QVERIFY(!one.gone);
    QCOMPARE(pins.first().songs, 3);
    QCOMPARE(pins.last().songs, 2);
    QCOMPARE(r.in(r.files()).size(), 4);
    QVERIFY(said.isEmpty());
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1"), &error));
    QVERIFY(!error.isEmpty());
}

void RemotePinsR3Test::aHeldCatalogueStopsNoFetch()
{
    // The songs of a pin are fetched and given while another program holds the catalogue.
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({ r.mute() });
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const Holder held(r.remoteData() + s(u"/n1/remote.db"));
    QVERIFY(held.ok);
    r.pins->setServers({ r.server() });
    QVERIFY(QTest::qWaitFor([&r] { return r.whole(kAlbum); }, 8000)); // by the clock: a look may wait for the holder
}

void RemotePinsR3Test::aHeldListIsLookedAtAgain()
{
    // RM-PIN: kept.db is held as the songs are to be fetched: nothing is, that is said once, and it goes on by itself, with
    // no sync, when the list is free. No pin is taken meanwhile, of any server.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.mute(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QSignalSpy said(r.pins.get(), &Pins::said);
    {
        const Holder held(r.kept() + s(u"/kept.db"));
        QVERIFY(held.ok);
        r.pins->setServers({ r.server(), r.server(s(u"n2")) });
        QTRY_COMPARE(said.size(), 1);
        QVERIFY(said.first().at(1).toString().startsWith(kUnread));
        QCOMPARE(said.first().at(0).toString(), s(u"n1"));
        QVERIFY(!r.pins->pin(s(u"n2"), Album, s(u"a1")));
        QTest::qWait(3000);
        QCOMPARE(r.streams(), 0);
        QCOMPARE(said.size(), 1);
    }
    QTRY_VERIFY_WITH_TIMEOUT(r.whole(kAlbum), 15000);
}

void RemotePinsR3Test::aDamagedListIsNeverBegunAnew_data()
{
    QTest::addColumn<int>("how");
    QTest::newRow("it is no database") << 0;
    QTest::newRow("it is empty") << 1;
    QTest::newRow("it is gone") << 2;
    QTest::newRow("it has lost its tables") << 3;
    QTest::newRow("it is another address's") << 4;
}
void RemotePinsR3Test::aDamagedListIsNeverBegunAnew()
{
    // RM-PIN: files/ is full, and kept.db cannot be used. Neither a start, a sync, a pin nor an unpin writes it, removes a copy
    // or fetches one. That is said once. Put right, everything is there, with nothing fetched.
    QFETCH(int, how);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins.reset();
    const QString list = r.kept() + s(u"/kept.db");
    const QByteArray good = bytesOf(list);
    const QStringList copies = r.in(r.files());
    if (how == 0) {
        QVERIFY(put(list, QByteArray(20000, 'x')));
    } else if (how == 1) {
        QVERIFY(put(list, QByteArray()));
    } else if (how == 2) {
        QVERIFY(QFile::remove(list));
    } else if (how == 3) {
        for (const char16_t *table : { u"kept_songs", u"kept_members", u"kept_pins", u"kept_for" })
            QCOMPARE(sqlOn(list, s(u"DROP TABLE ") + s(table)), QStringList());
    } else {
        QCOMPARE(sqlOn(list, s(u"UPDATE kept_for SET address = 'http://127.0.0.1:1'")), QStringList());
    }
    const QByteArray bad = bytesOf(list);
    r.make();
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server() });
    QTRY_COMPARE(said.size(), 1);
    QVERIFY(said.first().at(1).toString().startsWith(kUnread));
    QVERIFY(!r.whole({ s(u"s0") }));
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QVERIFY(r.syncAndTell());
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0"), &error));
    QVERIFY2(error.startsWith(kUnread), qPrintable(error));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    r.pins->setServers({ r.server() });
    QTest::qWait(500);
    QCOMPARE(bytesOf(list), bad);
    QCOMPARE(r.in(r.files()), copies);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(said.size(), 1);
    QVERIFY(put(list, good));
    r.pins->setServers({ r.server() });
    QVERIFY(r.whole(kAlbum));
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR3Test::aCopyNoListNamesIsLeft()
{
    // A file of the shape of ours that the table does not name (kept.db was put back from a backup): never removed.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    const QString path = r.files() + u'/' + kName;
    QVERIFY(put(path, "a copy"));
    QVERIFY(r.syncAndTell());
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    r.pins->setServers({ r.server() });
    QCOMPARE(r.in(r.files()), QStringList { kName });
    QCOMPARE(bytesOf(path), QByteArray("a copy"));
}

void RemotePinsR3Test::aSongUnderAPinAgainMustFit()
{
    // a0 is unpinned while files/ is away: its rows stay. Another server's album takes the room. Then a pinned list gets
    // a0's songs: what does not fit is not kept.
    Rig r;
    QVERIFY(r.start());
    r.fake.playlists[0].songIds = { s(u"s3") };
    QVERIFY(r.syncAndTell());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    r.pins->setCapBytes(400000);
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QVERIFY(pinnedWhole(r));
    QVERIFY(QFile::rename(r.files(), r.files() + s(u"-away")));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a0")));
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kAlbum));
    r.fake.playlists[0].songIds = { s(u"s3"), s(u"s0"), s(u"s1"), s(u"s2") };
    QSignalSpy said(r.pins.get(), &Pins::said);
    QVERIFY(r.syncAndTell());
    QTest::qWait(1500);
    QVERIFY2(r.pins->bytesHeld() <= 400000, qPrintable(QString::number(r.pins->bytesHeld())));
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(), Pins::unfitWords(1));
    // (N-9b1 round 4) the one that did not fit is asked for like a new song when its album is pinned
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0")));
}

void RemotePinsR3Test::aSongTooBigForTheDriveHoldsNoOtherServerBack()
{
    // n1's song does not fit the drive any more; n2's do, and come.
    Rig r;
    QVERIFY(r.start());
    r.setAudio(0, 400000, 'z');
    QVERIFY(r.sync());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.mute(), r.mute(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    r.driveFree = 200000;
    r.pins->setRetryMs(60000);
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QTRY_VERIFY(wholeAt(r, s(u"n2"), kOther));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(), Pins::fullWords());
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
}

void RemotePinsR3Test::anAnswerWithoutEndHoldsNoneBack_data()
{
    QTest::addColumn<QByteArray>("head");
    QTest::addColumn<int>("first");
    QTest::addColumn<int>("piece");
    QTest::newRow("a 500 that pours") << QByteArray("HTTP/1.1 500 No\r\nContent-Type: text/html\r\n") << 0 << 50000;
    QTest::newRow("JSON that drips") << QByteArray("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n") << 0 << 1;
    QTest::newRow("a song that begins well, and drips") << QByteArray("HTTP/1.1 200 OK\r\nContent-Type: audio/flac\r\nContent-Length: 400000\r\n") << 100000 << 1;
}
void RemotePinsR3Test::anAnswerWithoutEndHoldsNoneBack()
{
    // Another server's answer has no end. It is broken off, and n1's songs come.
    QFETCH(QByteArray, head);
    QFETCH(int, first);
    QFETCH(int, piece);
    QTcpServer pours;
    QVERIFY(pours.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&pours, &QTcpServer::newConnection, &pours, [&] {
        while (QTcpSocket *socket = pours.nextPendingConnection()) {
            socket->write(head + "Connection: close\r\n\r\n" + QByteArray(first, 'x'));
            auto *timer = new QTimer(socket);
            QObject::connect(timer, &QTimer::timeout, socket, [socket, piece] { socket->write(QByteArray(piece, ' ')); });
            timer->start(20);
        }
    });
    Rig r;
    QVERIFY(r.start());
    r.setAudio(0, 400000, 'z');
    QVERIFY(r.sync(s(u"n2")));
    Server second { s(u"n2"), QUrl(QStringLiteral("http://127.0.0.1:%1").arg(pours.serverPort())), QString() };
    storedBy(r, s(u"n2"), s(u"http://127.0.0.1:%1").arg(pours.serverPort()));
    r.pins->setServers({ second, r.mute() });
    r.pins->setTimeoutMs(300);
    r.pins->setRetryMs(60000);
    QVERIFY(r.pins->pin(s(u"n2"), Playlist, s(u"pl1")));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a1")));
    second.apiKey = r.fake.key;
    r.pins->setServers({ second, r.server() });
    QTRY_VERIFY_WITH_TIMEOUT(r.whole(kOther), 10000);
    QVERIFY(r.in(r.keptAt(s(u"http://127.0.0.1:%1").arg(pours.serverPort())) + s(u"/files")).isEmpty());
}

void RemotePinsR3Test::aCopyOneByteShortIsFetchedAgain()
{
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    QFile copy(r.pins->localCopy(r.uri(s(u"s1"))));
    QVERIFY(copy.resize(60999));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
    r.pins->setServers({ r.server() });
    QTRY_COMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
    QCOMPARE(r.streams(), 4);
    QCOMPARE(r.in(r.files()).size(), 3);
}

void RemotePinsR3Test::anOldNameIsNotForgotten()
{
    // files/ was away: s1's old copy is not counted, and a new version by another name was whole when linuxBee stopped. Both
    // names are in the table: one copy is left in the end.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(pinnedWhole(r));
    r.pins->setServers({ r.mute() });
    r.setAudio(1, 50000, 'n');
    QVERIFY(r.sync());
    QVERIFY(put(r.files() + u'/' + kName, r.fake.songs[1].audio));
    QCOMPARE(sqlOn(r.kept() + s(u"/kept.db"), s(u"UPDATE kept_songs SET have = 0, want = 50000, next = '%1' WHERE songId = 's1'").arg(kName)), QStringList());
    r.pins->setServers({ r.server() });
    QTRY_COMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
    QTest::qWait(300);
    QCOMPARE(r.in(r.files()).size(), 3);
}

QTEST_GUILESS_MAIN(RemotePinsR3Test)
#include "tst_remote_pins_r3.moc"
