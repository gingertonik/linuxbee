// LOCKED ACCEPTANCE TEST (N-9b1: albums and playlists kept on this computer). Written by the planner, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is reported,
// with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PIN). It writes and deletes files: many rows are about what must NOT be
// written or deleted. How pins are stored, and what a copy is named, is the builder's: no row says either.
#include <QDir>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <optional>

#include <csignal>
#include <sys/resource.h>

#include "remote/pins.h"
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

class RemotePinsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aPinnedAlbumIsFetchedWhole();
    void whatIsNotInTheCatalogueIsRefused();
    void aSongInTwoPinsIsOneCopy();
    void aHalfCopyIsNeverUsed();
    void aSongOfAnotherLengthIsNotKept();
    void aPinThatDoesNotFitIsRefused();
    void theDrivesRoomCountsToo();
    void aFullDiskLeavesNoHalfCopy();
    void theWordsSayTheRoom();
    void aChangedSongIsFetchedAgainWhileTheOldPlays();
    void aVanishedIdIsFollowed();
    void aRenumberedAlbumIsFollowed();
    void aSongGoneFromTheServerIsKept();
    void nothingIsRemovedWithoutProof_data();
    void nothingIsRemovedWithoutProof();
    void aGoneAlbumOrListKeepsItsCopies();
    void aPinnedListFollowsItsEdits();
    void aListThatOutgrowsTheCapKeepsWhatItHas();
    void noTextOfTheServersIsInAPath();
    void aLinkIsNeverFollowed();
    void aFilesFolderThatIsALinkIsNotUsed();
    void whatIsNotOursIsLeft();
    void pinsAreThereAtTheNextStart();
    void aRefusedKeyIsAskedNothingMore();
    void aRemovedServerKeepsItsCopies();
    void copiesBelongToAnAddress();
};

void RemotePinsTest::aPinnedAlbumIsFetchedWhole()
{
    // RM-PIN: every song of the album, byte for byte, each in files/; the key in the form body only.
    Rig r;
    QVERIFY(r.start());
    QSignalSpy changed(r.pins.get(), &Pins::changed);
    QString error;
    QVERIFY2(r.pins->pin(s(u"n1"), Album, s(u"a0"), &error), qPrintable(error));
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QCOMPARE(r.pins->pins(s(u"n1")).first().songs, 3);
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    for (int i = 0; i < 3; ++i) {
        const QString id = s(u"s%1").arg(i);
        QCOMPARE(r.copyOf(id), r.fake.songs[i].audio);
        QCOMPARE(QFileInfo(r.pins->localCopy(r.uri(id))).absolutePath(), r.files());
    }
    QVERIFY(r.pins->localCopy(r.uri(s(u"s3"))).isEmpty());
    const Pins::Pinned p = r.pins->pins(s(u"n1")).first();
    QCOMPARE(p.kind, Album);
    QCOMPARE(p.id, s(u"a0"));
    QCOMPARE(p.name, s(u"Album 0"));
    QCOMPARE(p.artist, s(u"Artist 0"));
    QCOMPARE(p.whole, 3);
    QVERIFY(!p.gone);
    QCOMPARE(r.pins->bytesHeld(), qint64(183000));
    QCOMPARE(r.in(r.files()).size(), 3); // no half copy is left beside them
    QVERIFY(changed.size() >= 1);
    QCOMPARE(r.streams(), 3);
    for (const FakeSubsonic::Request &x : r.fake.requestsTo(s(u"stream"))) {
        QCOMPARE(x.method, QByteArray("POST"));
        QCOMPARE(x.query.queryItemValue(s(u"format")), s(u"raw"));
        QVERIFY(!x.urlQuery.hasQueryItem(s(u"apiKey")));
    }
    QTest::qWait(300);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsTest::whatIsNotInTheCatalogueIsRefused()
{
    // RM-PIN: an album or a list the catalogue does not hold, a server with no catalogue, a key that is no key.
    Rig r;
    QVERIFY(r.start());
    const QStringList before = r.outside();
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a9"), &error));
    QCOMPARE(error, s(u"The album is not in Navidrome's catalogue."));
    QVERIFY(!r.pins->pin(s(u"n1"), Playlist, s(u"pl9"), &error));
    QCOMPARE(error, s(u"The playlist is not in Navidrome's catalogue."));
    QVERIFY(!r.pins->pin(s(u"n5"), Album, s(u"a0"), &error));
    QVERIFY(!r.pins->pin(s(u"../n1"), Album, s(u"a0"), &error));
    QVERIFY(!r.pins->pin(QString(), Album, s(u"a0"), &error));
    QTest::qWait(200);
    QCOMPARE(r.streams(), 0);
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QCOMPARE(r.outside(), before);
    QVERIFY(!QFileInfo::exists(r.remoteData() + s(u"/kept")));
}

void RemotePinsTest::aSongInTwoPinsIsOneCopy()
{
    // RM-PIN: s0 is in the album and (twice) in the list: fetched once, one file; it goes with the last pin.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2"), s(u"s4") }));
    QCOMPARE(r.streams(), 4);
    QCOMPARE(r.in(r.files()).size(), 4);
    QCOMPARE(r.pins->bytesHeld(), qint64(60000 + 61000 + 62000 + 64000));
    QCOMPARE(r.pins->pins(s(u"n1")).last().songs, 2); // the list: a song twice is one
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
    QCOMPARE(r.in(r.files()).size(), 2);
    r.pins->unpin(s(u"n1"), Playlist, s(u"pl1"));
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
}

void RemotePinsTest::aHalfCopyIsNeverUsed()
{
    // RM-PIN: the first answer stops at 40 per cent. No copy is given for it; it is fetched again after the wait.
    Rig r;
    QVERIFY(r.start());
    r.fake.cutAtPercent = 40;
    r.pins->setRetryMs(700);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE(r.streams(), 1);
    QTest::qWait(300);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    QCOMPARE(r.pins->pins(s(u"n1")).first().whole, 0);
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
    QCOMPARE(r.streams(), 4);
    QCOMPARE(r.in(r.files()).size(), 3);
}

void RemotePinsTest::aSongOfAnotherLengthIsNotKept()
{
    // RM-PIN: what comes is not the length the catalogue says: not kept, and not asked for again and again. After a
    // sync that says the right length it is.
    Rig r;
    QVERIFY(r.start());
    r.fake.songs[1].audio.append('x'); // the catalogue still says 61,000
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s2") }));
    QTest::qWait(900);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
    QCOMPARE(r.streams(), 3);
    QCOMPARE(r.in(r.files()).size(), 2);
    r.fake.songs[1].size = r.fake.songs[1].audio.size();
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole({ s(u"s1") }));
    QCOMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
}

void RemotePinsTest::aPinThatDoesNotFitIsRefused()
{
    // RM-PIN, the cap: the second album does not fit beside the first, though the first is not fetched yet: refused
    // whole, in words; nothing of it is fetched, and nothing of the first is removed.
    Rig r;
    QVERIFY(r.start());
    r.pins->setCapBytes(300000);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0"))); // 183,000
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1"), &error)); // 192,000 more
    QCOMPARE(error, Pins::capWords(192000, 117000, 300000));
    QVERIFY(!error.isEmpty());
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1"))); // s4 only is new: 64,000
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2"), s(u"s4") }));
    QTest::qWait(200);
    QCOMPARE(r.streams(), 4);
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 2);
}

void RemotePinsTest::theDrivesRoomCountsToo()
{
    // RM-PIN, the drive: the pin fits the cap and not the drive, once the margin (1,000 here) is left alone: refused.
    // Room that goes after the pin is taken: nothing more is fetched, that is said, and it goes on when there is room.
    Rig r;
    QVERIFY(r.start());
    r.driveFree = 183500;
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0"), &error));
    QCOMPARE(error, Pins::driveWords(183000, 182500));
    QVERIFY(!error.isEmpty());
    QCOMPARE(r.streams(), 0);
    r.driveFree = 184000;
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    r.driveFree = 20000; // taken by something else, before the first fetch
    QSignalSpy said(r.pins.get(), &Pins::said);
    QTRY_VERIFY(r.streams() >= 1 || !said.isEmpty());
    const int asked = r.streams(); // the first may have gone already
    QVERIFY(asked <= 1);
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(said.first().at(1).toString(), Pins::fullWords());
    QTest::qWait(700);
    QCOMPARE(r.streams(), asked);
    QCOMPARE(said.size(), 1); // said once, not at every try
    r.driveFree = 1000000000;
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
}

void RemotePinsTest::aFullDiskLeavesNoHalfCopy()
{
    // RM-PIN: a write that fails (here: no file may grow past 200,000 bytes, and the song is 400,000) leaves nothing in
    // files/, is said, and is not a copy. It is fetched when the writes work again.
    Rig r;
    QVERIFY(r.start());
    r.setAudio(0, 400000, 'z');
    QVERIFY(r.syncAndTell());
    rlimit was {};
    QCOMPARE(getrlimit(RLIMIT_FSIZE, &was), 0);
    const auto oldSignal = std::signal(SIGXFSZ, SIG_IGN);
    rlimit low = was;
    low.rlim_cur = 200000;
    QCOMPARE(setrlimit(RLIMIT_FSIZE, &low), 0);
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setRetryMs(2000); // so that no other fetch is on its way when the folder is looked at
    const bool pinned = r.pins->pin(s(u"n1"), Playlist, s(u"pl1")); // s0 and s4
    QElapsedTimer t;
    t.start();
    while (said.isEmpty() && t.elapsed() < 10000)
        QTest::qWait(10);
    QTest::qWait(200);
    const QStringList left = r.in(r.files());
    const bool none = r.pins->localCopy(r.uri(s(u"s0"))).isEmpty();
    setrlimit(RLIMIT_FSIZE, &was);
    std::signal(SIGXFSZ, oldSignal);
    QVERIFY(pinned);
    QVERIFY(none);
    QVERIFY(left.size() <= 1); // s4's whole copy, if it was fetched meanwhile
    for (const QString &name : left)
        QCOMPARE(QFileInfo(r.files() + u'/' + name).size(), qint64(64000));
    QVERIFY(!said.isEmpty());
    QCOMPARE(said.first().at(1).toString(), Pins::fullWords());
    QTRY_VERIFY_WITH_TIMEOUT(r.whole({ s(u"s0"), s(u"s4") }), 15000);
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
}

void RemotePinsTest::theWordsSayTheRoom()
{
    // RM-PIN, the numbers: GB of 10^9 with one decimal, whole MB below that; a need rounded up, what is left down.
    QCOMPARE(Pins::capWords(3010000000, 1299999999, 20000000000), s(u"This needs 3.1 GB, and 1.2 GB of the 20.0 GB for kept songs is left."));
    QCOMPARE(Pins::capWords(999000001, 500999999, 20000000000), s(u"This needs 1.0 GB, and 500 MB of the 20.0 GB for kept songs is left."));
    QCOMPARE(Pins::capWords(1, 0, 20000000000), s(u"This needs 1 MB, and 0 MB of the 20.0 GB for kept songs is left."));
    QCOMPARE(Pins::driveWords(3000000000, 2999999999), s(u"This needs 3.0 GB, and the disk has 2.9 GB to spare."));
    QCOMPARE(Pins::driveWords(5000000, -7), s(u"This needs 5 MB, and the disk has 0 MB to spare."));
    QCOMPARE(Pins::goneWords(1), s(u"1 kept song is gone from the server or was replaced there. Its copy stays until you unpin it."));
    QCOMPARE(Pins::goneWords(2), s(u"2 kept songs are gone from the server or were replaced there. Their copies stay until you unpin them."));
    QCOMPARE(Pins::unfitWords(1), s(u"1 song of a pinned list does not fit, and is not kept"));
    QCOMPARE(Pins::unfitWords(3), s(u"3 songs of pinned lists do not fit, and are not kept"));
    QCOMPARE(Pins::fullWords(), s(u"The disk is full: pinned songs are not being fetched."));
}

void RemotePinsTest::aChangedSongIsFetchedAgainWhileTheOldPlays()
{
    // RM-PIN: s1 was re-tagged (its size changed). The old copy is given until the new one is whole; then the new, and
    // only it is on the drive.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QByteArray old = r.fake.songs[1].audio;
    r.setAudio(1, 70000, 'N');
    r.fake.streamDelayMs = 600;
    QVERIFY(r.syncAndTell());
    QTRY_COMPARE(r.streams(), 4);
    QCOMPARE(r.copyOf(s(u"s1")), old);
    QTRY_COMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
    QCOMPARE(r.in(r.files()).size(), 3);
    QCOMPARE(r.streams(), 4); // the others were not asked for
    QCOMPARE(r.pins->bytesHeld(), qint64(60000 + 70000 + 62000));
}

void RemotePinsTest::aVanishedIdIsFollowed()
{
    // RM-PIN: s1 has another id, the same song otherwise: its copy is the new id's, with nothing fetched. With another
    // size too, it is followed and fetched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.fake.songs[1].id = s(u"new1");
    QVERIFY(r.syncAndTell());
    QCOMPARE(r.copyOf(s(u"new1")), r.fake.songs[1].audio);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
    QTest::qWait(300);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(r.pins->pins(s(u"n1")).first().whole, 3);
    r.fake.songs[2].id = s(u"new2");
    r.setAudio(2, 65000, 'M');
    QVERIFY(r.syncAndTell());
    QTRY_COMPARE(r.copyOf(s(u"new2")), r.fake.songs[2].audio);
    // (N-9b1 round 5) another size is another file: fetched beside the old copy, which stays until the unpin
    QCOMPARE(r.in(r.files()).size(), 4);
    QVERIFY(!r.pins->localCopy(r.uri(s(u"s2"))).isEmpty());
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(), Pins::goneWords(1));
}

void RemotePinsTest::aRenumberedAlbumIsFollowed()
{
    // RM-PIN: the album and all its songs have new ids: the pin is the new album's, with nothing fetched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    for (int i = 0; i < 3; ++i) {
        r.fake.songs[i].id = s(u"x%1").arg(i);
        r.fake.songs[i].albumId = s(u"b0");
    }
    r.fake.albums[0].id = s(u"b0");
    r.fake.playlists[0].songIds = { s(u"x0") };
    QVERIFY(r.syncAndTell());
    QVERIFY(r.whole({ s(u"x0"), s(u"x1"), s(u"x2") }));
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"b0"));
    QVERIFY(!r.pins->pins(s(u"n1")).first().gone);
    QTest::qWait(300);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsTest::aSongGoneFromTheServerIsKept()
{
    // RM-PIN: s1 left the server's answers and nothing fits it. Navidrome answers so too while a drive is not mounted,
    // and counts so (getScanStatus): the sync looks whole. Its copy stays, said once; it is there when the song comes
    // back, with nothing fetched; and it goes with the pin.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QSignalSpy said(r.pins.get(), &Pins::said);
    const FakeSubsonic::Song hidden = r.fake.songs.takeAt(1);
    for (int time = 0; time < 2; ++time) {
        QVERIFY(r.syncAndTell());
        QVERIFY(!r.last.removalsHeld); // nothing in the report tells it from a song that was deleted
        QCOMPARE(r.in(r.files()).size(), 3);
        QCOMPARE(r.copyOf(s(u"s1")), hidden.audio);
        QCOMPARE(r.pins->pins(s(u"n1")).first().songs, 3);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), Pins::goneWords(1));
    }
    r.fake.songs.insert(1, hidden);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(r.copyOf(s(u"s1")), hidden.audio);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(said.size(), 1);
    r.fake.songs.removeAt(1);
    QVERIFY(r.syncAndTell());
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.in(r.files()).isEmpty());
}

void RemotePinsTest::nothingIsRemovedWithoutProof_data()
{
    QTest::addColumn<bool>("completed");
    QTest::addColumn<bool>("held");
    QTest::addColumn<int>("songs");
    QTest::newRow("a sync that did not complete") << false << false << 5;
    QTest::newRow("a sync that held its removals") << true << true << 5;
    QTest::newRow("a server that has no song") << true << false << 0;
}

void RemotePinsTest::nothingIsRemovedWithoutProof()
{
    // RM-PIN: s4 was taken out of the list (and s1 left the server), but the report does not prove it: every copy stays.
    QFETCH(bool, completed);
    QFETCH(bool, held);
    QFETCH(int, songs);
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2"), s(u"s4") }));
    const QStringList was = r.in(r.files());
    r.fake.songs.removeAt(1);
    r.fake.playlists[0].songIds = { s(u"s0") };
    QVERIFY(r.sync());
    SyncReport report = r.last;
    report.completed = completed;
    report.removalsHeld = held;
    report.songs = songs;
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->catalogueSynced(s(u"n1"), report);
    QTest::qWait(200);
    QCOMPARE(r.in(r.files()), was);
    QCOMPARE(r.pins->bytesHeld(), qint64(60000 + 61000 + 62000 + 64000));
    QVERIFY(said.isEmpty());
    r.pins->catalogueSynced(s(u"n1"), r.last); // with the proof s4's goes, and only that: s1's stays (it left the server)
    QCOMPARE(r.in(r.files()).size(), 3);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s4"))).isEmpty());
    QVERIFY(!r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
}

void RemotePinsTest::aGoneAlbumOrListKeepsItsCopies()
{
    // RM-PIN: the whole album, and the list, left the server: both pins stay, marked, with every copy, until unpinned.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2"), s(u"s4") }));
    const QStringList was = r.in(r.files());
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeAt(0);
    r.fake.playlists.clear();
    for (int time = 0; time < 2; ++time) {
        QVERIFY(r.syncAndTell());
        QCOMPARE(r.in(r.files()), was);
        QCOMPARE(r.pins->pins(s(u"n1")).size(), 2);
        QVERIFY(r.pins->pins(s(u"n1")).first().gone);
        QVERIFY(r.pins->pins(s(u"n1")).last().gone);
    }
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QCOMPARE(r.in(r.files()).size(), 2); // s0 and s4, the list's
    r.pins->unpin(s(u"n1"), Playlist, s(u"pl1"));
    QVERIFY(r.in(r.files()).isEmpty());
}

void RemotePinsTest::aPinnedListFollowsItsEdits()
{
    // RM-PIN: a song added to the list is fetched after the sync, one taken out loses its copy, and nothing is said.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.fake.playlists[0].songIds = { s(u"s5"), s(u"s0") };
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s5") }));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s4"))).isEmpty());
    QCOMPARE(r.in(r.files()).size(), 2);
    QVERIFY(said.isEmpty());
}

void RemotePinsTest::aListThatOutgrowsTheCapKeepsWhatItHas()
{
    // RM-PIN: the list grew past the cap: what it had stays, what fits is fetched in order, the rest is said; a later
    // sync with more room fetches it.
    Rig r;
    QVERIFY(r.start());
    r.pins->setCapBytes(200000);
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1"))); // s0, s4: 124,000
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.fake.playlists[0].songIds = { s(u"s0"), s(u"s4"), s(u"s1"), s(u"s2"), s(u"s3") }; // s1 fits (185,000)
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4"), s(u"s1") }));
    QTest::qWait(300);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(), Pins::unfitWords(2));
    QCOMPARE(r.pins->pins(s(u"n1")).first().songs, 5);
    QCOMPARE(r.pins->pins(s(u"n1")).first().whole, 3);
    r.pins->setCapBytes(1000000);
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole({ s(u"s2"), s(u"s3") }));
}

void RemotePinsTest::noTextOfTheServersIsInAPath()
{
    // RM-PIN, RM-URI: ids and suffixes that would leave files/, or clash, if they were names. Every song has a copy of
    // its own; the names are plain; nothing outside files/ is written, changed or removed, at the pin or the unpin.
    Rig r;
    QVERIFY(r.start());
    const QStringList ids { s(u"../../escape"), s(u"/tmp/../etc/x"), s(u"a%2fb"), s(u"a/b"), s(u"nul") + QChar(0) + s(u"x"),
        QString(4096, u'L'), s(u"case"), s(u"CASE"), s(u".."), s(u"."), s(u"-rf"), s(u"new\nline") };
    const QStringList suffixes { s(u"../x"), s(u"/etc/passwd"), s(u"flac"), s(u"FLAC"), s(u"sh"), s(u"mp3/../../y"), s(u"flac"),
        s(u"flac"), QString(), s(u"part"), s(u"."), s(u"m4a ") };
    r.fake.fill(int(ids.size()), int(ids.size()));
    for (int i = 0; i < ids.size(); ++i) {
        r.fake.songs[i].id = ids.at(i);
        r.fake.songs[i].suffix = suffixes.at(i);
        r.setAudio(i, 5000 + i, char('A' + i));
    }
    r.fake.playlists.clear();
    QVERIFY(r.sync());
    QDir().mkpath(r.dir.path() + s(u"/data/escape"));
    QVERIFY(put(r.dir.path() + s(u"/data/escape/kept"), "outside"));
    QVERIFY(put(r.remoteData() + s(u"/escape"), "outside"));
    QVERIFY(put(r.remoteData() + s(u"/n1/escape"), "outside"));
    const QStringList outside = r.outside();
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY_WITH_TIMEOUT(r.whole(ids), 15000);
    for (int i = 0; i < ids.size(); ++i)
        QCOMPARE(r.copyOf(ids.at(i)), r.fake.songs[i].audio);
    const QStringList names = r.in(r.files());
    QCOMPARE(names.size(), ids.size());
    static const QRegularExpression plain(s(u"^[A-Za-z0-9_-]{1,80}(\\.(flac|mp3|ogg|opus|m4a|aac|wav|aiff|aif|wma|ape|wv|mpc))?$"));
    for (const QString &name : names) {
        QVERIFY2(plain.match(name).hasMatch(), qPrintable(name));
        QVERIFY(QFileInfo(r.files() + u'/' + name).isFile());
    }
    QCOMPARE(r.outside(), outside);
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(r.outside(), outside);
}

void RemotePinsTest::aLinkIsNeverFollowed()
{
    // RM-PIN: copies replaced by links to files of the owner's: no copy is given for one; fetching it again and
    // unpinning it replace and remove the link, and the file it leads to is untouched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QString mine = r.dir.path() + s(u"/mine.flac");
    for (const char16_t *id : { u"s1", u"s2" }) {
        const QString copy = r.pins->localCopy(r.uri(s(id)));
        QVERIFY(QFile::remove(copy));
        QVERIFY(put(mine + s(id), QByteArray(r.fake.songs[id[1] - u'0'].audio.size(), 'm'))); // the right length, too
        QVERIFY(QFile::link(mine + s(id), copy));
        QVERIFY(r.pins->localCopy(r.uri(s(id))).isEmpty());
    }
    r.setAudio(1, 70000, 'N');
    QVERIFY(r.syncAndTell());
    QTRY_COMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(QFileInfo(mine + s(u"s1")).size(), qint64(61000));
    QCOMPARE(QFileInfo(mine + s(u"s2")).size(), qint64(62000));
    QFile f(mine + s(u"s2"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.read(1), QByteArray("m"));
}

void RemotePinsTest::aFilesFolderThatIsALinkIsNotUsed()
{
    // RM-PIN: files/ is a link to a folder of the owner's: a pin is refused. Made one after a pin: nothing is fetched
    // into it, and an unpin removes nothing there.
    Rig r;
    QVERIFY(r.start());
    const QString mine = r.dir.path() + s(u"/mine");
    QVERIFY(QDir().mkpath(mine));
    QVERIFY(put(mine + s(u"/song.flac"), "mine"));
    QVERIFY(QDir().mkpath(r.kept()));
    QVERIFY(QFile::link(mine, r.files()));
    QString error;
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0"), &error));
    QCOMPARE(error, s(u"The folder for kept songs is a link, and is not used."));
    QTest::qWait(200);
    QCOMPARE(r.in(mine), QStringList { s(u"song.flac") });
    QVERIFY(QFile::remove(r.files()));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QStringList names = r.in(r.files());
    QVERIFY(QFile::rename(r.files(), r.files() + s(u"-was")));
    QCOMPARE(names.size(), 3);
    for (const QString &name : names)
        QVERIFY(put(mine + u'/' + name, "mine"));
    QVERIFY(QFile::link(mine, r.files()));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    r.setAudio(0, 90000, 'N');
    QVERIFY(r.syncAndTell());
    QTest::qWait(500);
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QCOMPARE(r.in(mine).size(), 4);
    for (const QString &name : names)
        QCOMPARE(QFileInfo(mine + u'/' + name).size(), qint64(4));
}

void RemotePinsTest::whatIsNotOursIsLeft()
{
    // RM-PIN: a file, and a folder, that linuxBee did not put in files/, and another server's copies, stay through a
    // sync with removals and an unpin.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a0")));
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE(r.pins->bytesHeld(), qint64(2 * 183000));
    QVERIFY(put(r.files() + s(u"/notes.txt"), "the owner's"));
    QVERIFY(put(r.files() + s(u"/song.flac.part"), "the owner's"));
    QVERIFY(QDir().mkpath(r.files() + s(u"/folder/in")));
    r.fake.songs.removeAt(1);
    QVERIFY(r.syncAndTell());
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QCOMPARE(r.in(r.files()), (QStringList { s(u"folder"), s(u"notes.txt"), s(u"song.flac.part") }));
    QCOMPARE(r.in(r.files(s(u"n2"))).size(), 3);
    QCOMPARE(r.pins->bytesHeld(s(u"n2")), qint64(183000));
    QCOMPARE(r.pins->bytesHeld(s(u"n1")), qint64(0));
}

void RemotePinsTest::pinsAreThereAtTheNextStart()
{
    // RM-PIN: linuxBee closes in the middle of a fetch: no half copy is left, and the next start has the pin, does not
    // fetch again what is whole, and fetches the rest. While its key is not read, the copies are still used.
    Rig r;
    QVERIFY(r.start());
    r.fake.streamDelayMs = 300;
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0") }));
    QTRY_COMPARE(r.streams(), 2);
    r.pins.reset();
    QCOMPARE(r.in(r.files()).size(), 1);
    r.fake.streamDelayMs = 0;
    const int asked = r.streams();
    r.make();
    r.pins->setServers({ r.mute() });
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
    QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
    QTest::qWait(300);
    QCOMPARE(r.streams(), asked); // no key yet: nothing is asked
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QCOMPARE(r.streams(), asked + 2);
    QCOMPARE(r.in(r.files()).size(), 3);
}

void RemotePinsTest::aRefusedKeyIsAskedNothingMore()
{
    // RM-PIN, RM-AUTH: the server refuses the key: one request, no copy, and none after the wait.
    Rig r;
    QVERIFY(r.start());
    r.fake.authError = 40;
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE(r.streams(), 1);
    QTest::qWait(800);
    QCOMPARE(r.streams(), 1);
    QVERIFY(r.in(r.files()).isEmpty());
}

void RemotePinsTest::aRemovedServerKeepsItsCopies()
{
    // RM-PIN: the server is removed while the second song is on its way: it is asked nothing more; pins and copies stay on
    // the drive and count against the cap. (N-9b1 round 3) They are not given before its address is added again.
    Rig r;
    QVERIFY(r.start());
    r.fake.streamDelayMs = 300;
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE(r.streams(), 2);
    r.pins->setServers({});
    QTest::qWait(800);
    QCOMPARE(r.streams(), 2);
    QCOMPARE(r.in(r.files()).size(), 1);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(60000));
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a1")));
    r.fake.streamDelayMs = 0;
    r.pins->setServers({ r.server() });
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QCOMPARE(r.streams(), 4);
}

void RemotePinsTest::copiesBelongToAnAddress()
{
    // RM-PIN, servers (N-9b1 round 3): n1 is removed and its address added again as n2: n2 has the pin and the copies at once,
    // before and after its first sync, with nothing fetched, moved or counted twice. Another address has nothing.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QStringList copies = r.in(r.files());
    const Server second = r.again(s(u"n1"), s(u"n2"));
    r.pins->setServers({ r.server(s(u"n3")) });
    QVERIFY(r.pins->pins(s(u"n3")).isEmpty());
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"), s(u"n3"))).isEmpty());
    QSignalSpy changed(r.pins.get(), &Pins::changed);
    r.pins->setServers({ second });
    QCOMPARE(changed.size(), 1); // what shows n2's pins looks at once
    QCOMPARE(changed.first().first().toString(), s(u"n2"));
    QCOMPARE(r.pins->pins(s(u"n2")).size(), 1);
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QCOMPARE(r.in(r.files()), copies);
    QCOMPARE(r.pins->bytesHeld(), qint64(183000));
    QCOMPARE(r.copyOf(s(u"s1"), s(u"n2")), r.fake.songs[1].audio);
    QVERIFY(r.sync(s(u"n2")));
    r.pins->catalogueSynced(s(u"n2"), r.last);
    QTest::qWait(400);
    QCOMPARE(r.streams(), 3);
    QCOMPARE(r.copyOf(s(u"s2"), s(u"n2")), r.fake.songs[2].audio);
    r.pins->unpin(s(u"n2"), Album, s(u"a0"));
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
    QVERIFY(r.in(r.files()).isEmpty());
}

QTEST_GUILESS_MAIN(RemotePinsTest)
#include "tst_remote_pins.moc"
