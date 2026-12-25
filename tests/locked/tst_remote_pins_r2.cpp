// LOCKED ACCEPTANCE TEST (N-9b1 round 2: the review of pinned albums and playlists, and the rulings on it). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to
// be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PIN). Every request goes to the fake (RM-ONLY is 127.0.0.1).
#include <QDir>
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
    QString files(const QString &key = s(u"n1")) const { return remoteData() + u'/' + key + s(u"/files"); }
    Server server(const QString &key = s(u"n1")) const { return { key, fake.url(), fake.key }; }
    QString uri(const QString &id, const QString &key = s(u"n1")) const { return songUri(key, id); }

    // Six songs, two albums (a0: s0 to s2, a1: s3 to s5), a list pl1 (s0, s4, s0). Song i is 60,000 + 1,000 i bytes.
    bool start()
    {
        if (!fake.listen())
            return false;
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
            if (path.startsWith(files() + u'/') || path == files() || path.contains(s(u"remote.db")))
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


#include <QSqlDatabase>
#include <QSqlError>
#include <QtEndian>
#include <QSqlQuery>

class RemotePinsR2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
        (void)&put;
    }
    void aHiddenSongIsNotTakenForItsRecordingElsewhere();
    void aHiddenAlbumIsNotTakenForAnother_data();
    void aHiddenAlbumIsNotTakenForAnother();
    void anUnpinnedAlbumDoesNotComeBackWithABrokenCarry();
    void noSizeOfTheServersPassesTheCap();
    void filesAwayForAMomentIsNoLoss();
    void aSongThatDripsHoldsNoneBack();
    void aSlowSongIsNotBrokenOff();
    void aSongThatKeepsFailingIsAskedLess_data();
    void aSongThatKeepsFailingIsAskedLess();
    void aRefusedNameHoldsOnlyItsSong_data();
    void aRefusedNameHoldsOnlyItsSong();
    void onlyANameOfOursIsEverRemoved();
    void aLinkIsNeverOpenedAsTheHalfCopy();
    void aCarryWithARefusedMoveLosesNothing();
    void aCarryKeepsWhatTheNewNameHas();
    void anUnpinWithARefusedRemovalForgetsNothing();
    void unpinnedWhileFilesIsAway();
    void manySongsAreOneWrite();
    void noSizeInATablePassesTheCap();
    void aListShownInPartIsNoProof();
    void aSongWithAnotherSuffixLeavesNoOldCopy();
    void oneByteShortWithNoLengthToldIsNoCopy();
};

namespace {
// Song `from`'s recording on another album, as another file.
void onACompilation(Rig &r, int from, const QString &album, const QString &name, const QString &artist)
{
    FakeSubsonic::Song x = r.fake.songs[from];
    x.id = s(u"c") + x.id;
    x.albumId = album;
    x.album = name;
    x.albumArtist = artist;
    x.audio = QByteArray(71000 + from, 'C');
    x.size = x.audio.size();
    r.fake.songs.append(x);
}
void addAlbum(Rig &r, const QString &id, const QString &name, const QString &artist)
{
    FakeSubsonic::Album a;
    a.id = id;
    a.name = name;
    a.artist = artist;
    r.fake.albums.append(a);
}
}

void RemotePinsR2Test::aHiddenSongIsNotTakenForItsRecordingElsewhere()
{
    // RM-PIN: s1's drive is not mounted on the server, and its recording is on a compilation too. The album still holds
    // s1: its copy stays, nothing is fetched, and it is there when the drive is back.
    Rig r;
    QVERIFY(r.start());
    r.fake.songs[1].mbid = s(u"rec1");
    onACompilation(r, 1, s(u"hits"), s(u"Hits"), s(u"Various"));
    addAlbum(r, s(u"hits"), s(u"Hits"), s(u"Various"));
    QVERIFY(r.sync());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const FakeSubsonic::Song hidden = r.fake.songs.takeAt(1);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(r.copyOf(s(u"s1")), hidden.audio);
    QCOMPARE(r.pins->pins(s(u"n1")).first().songs, 3);
    r.fake.songs.insert(1, hidden);
    QVERIFY(r.syncAndTell());
    QTest::qWait(300);
    QCOMPARE(r.copyOf(s(u"s1")), hidden.audio);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR2Test::aHiddenAlbumIsNotTakenForAnother_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("artist");
    QTest::addColumn<int>("songs");
    QTest::newRow("a compilation with one of its recordings") << s(u"Hits") << s(u"Various") << 1;
    QTest::newRow("another edition of its name, with other recordings") << s(u"Album 0") << s(u"Artist 0") << 3;
}

void RemotePinsR2Test::aHiddenAlbumIsNotTakenForAnother()
{
    // RM-PIN: the whole album is hidden: the pin stays its own, marked, with every copy; back, nothing is fetched.
    QFETCH(QString, name);
    QFETCH(QString, artist);
    QFETCH(int, songs);
    Rig r;
    QVERIFY(r.start());
    for (int i = 0; i < 3; ++i)
        r.fake.songs[i].mbid = s(u"rec%1").arg(i);
    for (int i = 0; i < songs; ++i) {
        onACompilation(r, i, s(u"other"), name, artist);
        if (songs == 3)
            r.fake.songs.last().mbid = s(u"live%1").arg(i);
    }
    addAlbum(r, s(u"other"), name, artist);
    QVERIFY(r.sync());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const auto all = r.fake.songs;
    const auto albums = r.fake.albums;
    r.fake.songs.remove(0, 3);
    r.fake.albums.removeAt(0);
    for (int time = 0; time < 2; ++time) {
        QVERIFY(r.syncAndTell());
        QTest::qWait(200);
        QCOMPARE(r.pins->pins(s(u"n1")).size(), 1);
        QCOMPARE(r.pins->pins(s(u"n1")).first().id, s(u"a0"));
        QVERIFY(r.pins->pins(s(u"n1")).first().gone);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(r.copyOf(s(u"s%1").arg(i)), all[i].audio);
    }
    r.fake.songs = all;
    r.fake.albums = albums;
    QVERIFY(r.syncAndTell());
    QTest::qWait(200);
    QVERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QVERIFY(!r.pins->pins(s(u"n1")).first().gone);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR2Test::anUnpinnedAlbumDoesNotComeBackWithABrokenCarry()
{
    // RM-PIN, carried: the old name's file is held by another program, so it cannot be emptied. The owner unpins the
    // album under its new name: it stays unpinned at the next setServers (one comes after every sync), and is not
    // fetched. When the old file is free it is emptied.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"holder"));
        db.setDatabaseName(r.remoteData() + s(u"/n1/remote.db"));
        QVERIFY(db.open());
        QVERIFY(QSqlQuery(db).exec(s(u"BEGIN IMMEDIATE")));
        r.pins->setServers({ r.server(s(u"n2")) });
        QCOMPARE(r.pins->pins(s(u"n2")).size(), 1);
        QVERIFY(!r.copyOf(s(u"s1"), s(u"n2")).isEmpty());
        r.pins->unpin(s(u"n2"), Album, s(u"a0"));
        r.pins->setServers({ r.server(s(u"n2")) });
        QTest::qWait(300);
        QVERIFY(r.pins->pins(s(u"n2")).isEmpty());
        QCOMPARE(r.streams(), 3);
        QVERIFY(QSqlQuery(db).exec(s(u"ROLLBACK")));
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"holder"));
    r.pins->setServers({ r.server(s(u"n2")) });
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QVERIFY(r.pins->pins(s(u"n2")).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
    QVERIFY(r.in(r.files()).isEmpty());
}

void RemotePinsR2Test::noSizeOfTheServersPassesTheCap()
{
    // RM-PIN, the cap: sizes whose sum is past a qint64 (1,024 of 2^53, the most the catalogue takes) are a pin that does
    // not fit.
    Rig r;
    QVERIFY(r.start());
    r.pins->setCapBytes(100000);
    r.fake.fill(1030, 10);
    FakeSubsonic::Playlist all;
    all.id = s(u"all");
    all.name = s(u"All");
    for (FakeSubsonic::Song &song : r.fake.songs) {
        song.size = qint64(1) << 53;
        all.songIds.append(song.id);
    }
    for (int i = 0; i < 2; ++i)
        r.setAudio(i, 60000, 'a');
    r.fake.playlists = { all };
    QVERIFY(r.sync());
    QVERIFY(!r.pins->pin(s(u"n1"), Playlist, s(u"all")));
    QTest::qWait(300);
    QCOMPARE(r.streams(), 0);
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
}

void RemotePinsR2Test::filesAwayForAMomentIsNoLoss()
{
    // RM-PIN: files/ was away while linuxBee looked, and is back: the copies are copies again, with nothing fetched.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QVERIFY(QFile::rename(r.files(), r.files() + s(u"-away")));
    r.fake.streamDelayMs = 5000; // the fetch that begins meanwhile brings nothing
    r.pins->setServers({ r.server() });
    QVERIFY(!r.whole({ s(u"s0") }));
    r.pins.reset();
    if (QFileInfo::exists(r.files()))
        QVERIFY(QDir().rmdir(r.files()));
    QVERIFY(QFile::rename(r.files() + s(u"-away"), r.files()));
    const int asked = r.streams();
    r.make();
    r.pins->setServers({ r.server() });
    QVERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QTest::qWait(300);
    QCOMPARE(r.streams(), asked);
}

namespace {

// What the test's own connection does to a remote.db: the first value of each row.
QStringList sql(const Rig &r, const QString &text, const QString &key = s(u"n1"))
{
    QStringList out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"pins-look"));
        db.setDatabaseName(r.remoteData() + u'/' + key + s(u"/remote.db"));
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

// How many writes the file has seen (SQLite's file change counter: one a transaction).
quint32 writes(const Rig &r)
{
    QFile f(r.remoteData() + s(u"/n1/remote.db"));
    if (!f.open(QIODevice::ReadOnly) || !f.seek(24))
        return 0;
    const QByteArray four = f.read(4);
    return qFromBigEndian<quint32>(four.constData());
}

int asked(const Rig &r, const QString &id)
{
    int n = 0;
    for (const FakeSubsonic::Request &q : r.fake.requestsTo(s(u"stream")))
        n += q.query.queryItemValue(s(u"id")) == id ? 1 : 0;
    return n;
}

const QString kName = QStringLiteral("0123456789abcdef0123456789abcdef.flac"); // of the shape of ours

// A folder that cannot be removed or replaced, at a name in files/.
bool block(const QString &path)
{
    return QDir().mkpath(path + QStringLiteral("/in"));
}

}

void RemotePinsR2Test::aSongThatDripsHoldsNoneBack()
{
    // RM-PIN: s0 comes a byte each 100 ms, never silent for the time limit. It is broken off, and the other songs, and the
    // other server's, come.
    Rig r;
    FakeSubsonic other;
    QVERIFY(r.start());
    QVERIFY(other.listen());
    r.pins->setTimeoutMs(500);
    r.fake.streamAs = [](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == QLatin1String("s0") ? 1 : 0; };
    QVERIFY(r.sync(s(u"n2")));
    Server second = r.server(s(u"n2"));
    second.address = other.url();
    second.apiKey = other.key;
    other.songs = r.fake.songs;
    r.pins->setServers({ r.server(), second });
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE(r.streams(), 1);
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a1")));
    QTRY_VERIFY_WITH_TIMEOUT(r.whole({ s(u"s1"), s(u"s2") }), 12000);
    QTRY_VERIFY_WITH_TIMEOUT(!r.pins->localCopy(r.uri(s(u"s3"), s(u"n2"))).isEmpty(), 12000);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    r.fake.streamAs = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(r.whole({ s(u"s0") }), 15000);
}

void RemotePinsR2Test::aSlowSongIsNotBrokenOff()
{
    // The other side: what comes slowly, and above the floor, is taken, however long it lasts: 400,000 bytes, 10,000 each
    // 100 ms, through two looks of the floor. The small ones are whole before they are looked at.
    Rig r;
    QVERIFY(r.start());
    r.pins->setTimeoutMs(500);
    r.setAudio(0, 400000, 'z');
    QVERIFY(r.syncAndTell());
    r.fake.streamAs = [](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == QLatin1String("s0") ? 4 : 0; };
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY_WITH_TIMEOUT(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }), 15000);
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
    QCOMPARE(r.streams(), 3);
}

void RemotePinsR2Test::aSongThatKeepsFailingIsAskedLess_data()
{
    QTest::addColumn<int>("as");
    QTest::newRow("cut half way") << 3;
    QTest::newRow("500") << -500;
    QTest::newRow("404") << -404;
}
void RemotePinsR2Test::aSongThatKeepsFailingIsAskedLess()
{
    // RM-PIN: 100 ms, 200, 400, 800, 1,600: six times in 3.1 s, where a wait that does not grow asks some thirty. The
    // others are whole meanwhile. A sync begins anew.
    QFETCH(int, as);
    Rig r;
    QVERIFY(r.start());
    r.pins->setRetryMs(100);
    r.fake.streamAs = [as](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == QLatin1String("s1") ? as : 0; };
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s2") }));
    QTest::qWait(3300);
    const int first = asked(r, s(u"s1"));
    QVERIFY2(first >= 3 && first <= 7, qPrintable(QString::number(first)));
    QTest::qWait(500);
    QVERIFY(asked(r, s(u"s1")) <= first + 1);
    const int before = asked(r, s(u"s1"));
    r.pins->catalogueSynced(s(u"n1"), r.last);
    QTest::qWait(900);
    QVERIFY2(asked(r, s(u"s1")) >= before + 2, qPrintable(QString::number(asked(r, s(u"s1")) - before)));
    r.fake.streamAs = nullptr;
    r.pins->catalogueSynced(s(u"n1"), r.last);
    QTRY_VERIFY(r.whole({ s(u"s1") }));
}

void RemotePinsR2Test::aRefusedNameHoldsOnlyItsSong_data()
{
    QTest::addColumn<QString>("at");
    QTest::newRow("at the copy's name") << QString();
    QTest::newRow("at the half copy's name") << s(u".part");
}
void RemotePinsR2Test::aRefusedNameHoldsOnlyItsSong()
{
    // RM-PIN: a folder is where s0's copy would be. s0 waits, longer each time, and that is said once; the others come.
    QFETCH(QString, at);
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({});
    r.pins->setRetryMs(100);
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET next = '%1' WHERE songId = 's0'").arg(kName)), QStringList());
    QVERIFY(block(r.files() + u'/' + kName + at));
    QSignalSpy said(r.pins.get(), &Pins::said);
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole({ s(u"s1"), s(u"s2") }));
    QTest::qWait(2000);
    QVERIFY2(asked(r, s(u"s0")) <= 6, qPrintable(QString::number(asked(r, s(u"s0")))));
    QVERIFY(r.pins->localCopy(r.uri(s(u"s0"))).isEmpty());
    QCOMPARE(said.size(), 1);
    QVERIFY(said.first().at(1).toString().startsWith(s(u"A kept song could not be written: ")));
    QVERIFY(QFileInfo(r.files() + u'/' + kName + at + s(u"/in")).isDir());
}

void RemotePinsR2Test::onlyANameOfOursIsEverRemoved()
{
    // The owner's files are safe from a table that names them: neither a start, a sync, a fetch nor an unpin touches one.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QString inside = r.files() + s(u"/notes.txt");
    const QString beside = r.remoteData() + s(u"/n1/beside.flac");
    const QString away = r.dir.path() + s(u"/away.flac");
    for (const QString &path : { inside, beside, away })
        QVERIFY(put(path, "the owner's"));
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET file = 'notes.txt', have = 11 WHERE songId = 's0'")), QStringList());
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET file = '../beside.flac', next = '../beside.flac', have = 11 WHERE songId = 's1'")), QStringList());
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET file = '%1', next = '%1' WHERE songId = 's2'").arg(away)), QStringList());
    for (const char16_t *id : { u"s0", u"s1", u"s2" })
        QVERIFY(r.pins->localCopy(r.uri(s(id))).isEmpty());
    r.pins->setServers({ r.server() });
    QVERIFY(r.syncAndTell());
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET file = 'notes.txt' WHERE songId = 's0'")), QStringList());
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET file = '../beside.flac' WHERE songId = 's1'")), QStringList());
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET next = '%1' WHERE songId = 's2'").arg(away)), QStringList());
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    for (const QString &path : { inside, beside, away }) {
        QFile f(path);
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(path));
        QCOMPARE(f.readAll(), QByteArray("the owner's"));
    }
}

void RemotePinsR2Test::aLinkIsNeverOpenedAsTheHalfCopy()
{
    // A link is where the half copy would be written, to a file of the owner's: the file stays as it is, the copy is whole.
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({});
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    const QString his = r.dir.path() + s(u"/his.flac");
    QVERIFY(put(his, "the owner's"));
    QCOMPARE(sql(r, s(u"UPDATE kept_songs SET next = '%1' WHERE songId = 's0'").arg(kName)), QStringList());
    QVERIFY(QFile::link(his, r.files() + u'/' + kName + s(u".part")));
    r.pins->setServers({ r.server() });
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QCOMPARE(r.copyOf(s(u"s0")), r.fake.songs[0].audio);
    QFile f(his);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArray("the owner's"));
}

void RemotePinsR2Test::aCarryWithARefusedMoveLosesNothing()
{
    // RM-PIN, carried: one file cannot be moved (a folder is at its name there). The old name keeps naming it, and the next
    // setServers finishes.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QString name = QFileInfo(r.pins->localCopy(r.uri(s(u"s1")))).fileName();
    const QString there = r.files(s(u"n2")) + u'/' + name;
    QVERIFY(block(there));
    r.fake.streamDelayMs = 5000; // what is asked for meanwhile brings nothing
    r.pins->setServers({ r.server(s(u"n2")) });
    QCOMPARE(QFileInfo(r.files() + u'/' + name).size(), qint64(61000));
    QCOMPARE(sql(r, s(u"SELECT file FROM kept_songs WHERE songId = 's1'")), QStringList { name });
    QVERIFY(QDir(there).removeRecursively());
    r.pins->setServers({ r.server(s(u"n2")) });
    QCOMPARE(r.copyOf(s(u"s1"), s(u"n2")), r.fake.songs[1].audio);
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(sql(r, s(u"SELECT songId FROM kept_songs")), QStringList());
}

void RemotePinsR2Test::aCarryKeepsWhatTheNewNameHas()
{
    // Both names have the album whole; the old one is taken out. The new one's copies stay its own, and the old ones go.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.sync(s(u"n2")));
    r.pins->setServers({ r.server(), r.server(s(u"n2")) });
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(r.pins->pin(s(u"n2"), Album, s(u"a0")));
    QTRY_COMPARE(r.pins->bytesHeld(), qint64(2 * 183000));
    const QStringList his = r.in(r.files(s(u"n2")));
    r.pins->setServers({ r.server(s(u"n2")) });
    QTest::qWait(300);
    QCOMPARE(r.in(r.files(s(u"n2"))), his);
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(183000));
    QCOMPARE(r.streams(), 6);
    for (int i = 0; i < 3; ++i)
        QCOMPARE(r.copyOf(s(u"s%1").arg(i), s(u"n2")), r.fake.songs[i].audio);
}

void RemotePinsR2Test::anUnpinWithARefusedRemovalForgetsNothing()
{
    // RM-PIN: a copy cannot be removed now. The table goes on naming it, so that it goes later.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    const QString path = r.pins->localCopy(r.uri(s(u"s1")));
    QVERIFY(QFile::rename(path, r.dir.path() + s(u"/aside")));
    QVERIFY(block(path));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QCOMPARE(sql(r, s(u"SELECT songId FROM kept_songs")), QStringList { s(u"s1") });
    QVERIFY(QDir(path).removeRecursively());
    QVERIFY(QFile::rename(r.dir.path() + s(u"/aside"), path));
    r.pins->setServers({ r.server() });
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(sql(r, s(u"SELECT songId FROM kept_songs")), QStringList());
}

void RemotePinsR2Test::unpinnedWhileFilesIsAway()
{
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    QVERIFY(QFile::rename(r.files(), r.files() + s(u"-away")));
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    r.pins->setServers({ r.server() });
    QVERIFY(!QFileInfo::exists(r.files())); // nothing to fetch: none is made
    QVERIFY(QFile::rename(r.files() + s(u"-away"), r.files()));
    r.pins->setServers({ r.server() });
    QVERIFY(r.in(r.files()).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
    QCOMPARE(sql(r, s(u"SELECT songId FROM kept_songs")), QStringList());
}

void RemotePinsR2Test::manySongsAreOneWrite()
{
    // RM-PIN: the window waits for these. The database's own count of writes, for 40 songs: an unpin, a start with every
    // copy gone, and an index for "does a pin hold this song".
    Rig r;
    QVERIFY(r.start());
    r.fake.fill(40, 40);
    for (int i = 0; i < 40; ++i)
        r.setAudio(i, 2000 + i, 'x');
    r.fake.playlists.clear();
    QVERIFY(r.syncAndTell());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_COMPARE_WITH_TIMEOUT(r.pins->pins(s(u"n1")).first().whole, 40, 20000);
    QCOMPARE(sql(r, s(u"SELECT count(*) > 0 FROM pragma_index_list('kept_members') AS l, pragma_index_info(l.name) AS i WHERE i.seqno = 0 AND i.name = 'songId'")), QStringList { s(u"1") });
    r.pins->setServers({});
    QVERIFY(QFile::rename(r.files(), r.files() + s(u"-away")));
    r.fake.streamDelayMs = 5000;
    quint32 before = writes(r);
    r.pins->setServers({ r.server() });
    QVERIFY2(writes(r) - before <= 5, qPrintable(QString::number(writes(r) - before)));
    r.pins->setServers({});
    if (QFileInfo::exists(r.files()))
        QVERIFY(QDir(r.files()).removeRecursively());
    QVERIFY(QFile::rename(r.files() + s(u"-away"), r.files()));
    before = writes(r);
    r.pins->unpin(s(u"n1"), Album, s(u"a0"));
    QVERIFY(r.in(r.files()).isEmpty());
    QVERIFY2(writes(r) - before <= 3, qPrintable(QString::number(writes(r) - before)));
}

void RemotePinsR2Test::noSizeInATablePassesTheCap()
{
    // 2^62 in the tables of three servers (a broken or hand-made file): their sum is past a number. A pin does not fit.
    Rig r;
    QVERIFY(r.start());
    r.pins->setServers({});
    for (const char16_t *key : { u"n2", u"n3", u"n4" }) {
        QVERIFY(r.sync(s(key)));
        QVERIFY(r.pins->pin(s(key), Album, s(u"a0")));
    }
    for (const char16_t *key : { u"n2", u"n3", u"n4" }) {
        QCOMPARE(sql(r, s(u"UPDATE kept_songs SET want = 4611686018427387904 WHERE songId = 's0'"), s(key)), QStringList());
    }
    QVERIFY(!r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QVERIFY(r.pins->pins(s(u"n1")).isEmpty());
    QCOMPARE(r.pins->bytesHeld(), qint64(0));
}

void RemotePinsR2Test::aListShownInPartIsNoProof()
{
    // RM-PIN: s4's file is missing for the list only (it is counted, and not shown), and s4 is in the catalogue: nobody
    // took it out, so its copy stays.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Playlist, s(u"pl1")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    r.fake.playlists[0].hidden = { s(u"s4") };
    QVERIFY(r.syncAndTell());
    QVERIFY(r.whole({ s(u"s0"), s(u"s4") }));
    r.fake.playlists[0].hidden.clear();
    QVERIFY(r.syncAndTell());
    QTest::qWait(200);
    QCOMPARE(r.streams(), 2);
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s0") }); // taken out: now it goes
    QVERIFY(r.syncAndTell());
    QVERIFY(r.pins->localCopy(r.uri(s(u"s4"))).isEmpty());
}

void RemotePinsR2Test::aSongWithAnotherSuffixLeavesNoOldCopy()
{
    Rig r;
    QVERIFY(r.start());
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s1"), s(u"s2") }));
    r.fake.songs[1].suffix = r.fake.songs[1].suffix == QLatin1String("mp3") ? s(u"flac") : s(u"mp3");
    r.setAudio(1, 50000, 'n');
    QVERIFY(r.syncAndTell());
    QTRY_COMPARE(r.copyOf(s(u"s1")), r.fake.songs[1].audio);
    QCOMPARE(r.in(r.files()).size(), 3);
    QCOMPARE(QFileInfo(r.pins->localCopy(r.uri(s(u"s1")))).suffix(), r.fake.songs[1].suffix);
}

void RemotePinsR2Test::oneByteShortWithNoLengthToldIsNoCopy()
{
    Rig r;
    QVERIFY(r.start());
    r.fake.streamAs = [](const FakeSubsonic::Request &q) { return q.query.queryItemValue(s(u"id")) == QLatin1String("s1") ? 2 : 0; };
    QVERIFY(r.pins->pin(s(u"n1"), Album, s(u"a0")));
    QTRY_VERIFY(r.whole({ s(u"s0"), s(u"s2") }));
    QTest::qWait(700);
    QVERIFY(r.pins->localCopy(r.uri(s(u"s1"))).isEmpty());
    QCOMPARE(r.in(r.files()).size(), 2);
    QCOMPARE(asked(r, s(u"s1")), 1); // not before the next sync
}

QTEST_GUILESS_MAIN(RemotePinsR2Test)
#include "tst_remote_pins_r2.moc"
