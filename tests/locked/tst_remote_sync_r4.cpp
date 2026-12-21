// LOCKED ACCEPTANCE TEST (N-1 round 4: one row for every cell of logs/fix-n1-r4/INVENTORY.md that can lose
// data and that no earlier round locks). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-SYNC, RM-SCAN and RM-BUDGET as round 4 words them). Every request
// goes to the fake server in this process; LINUXBEE_REMOTE_ONLY is 127.0.0.1. No real server is contacted.
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <memory>
#include <optional>

#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

using Reshape = std::function<void(const QString &endpoint, QJsonObject *body)>;
using Change = std::function<void(QJsonObject *)>;
Q_DECLARE_METATYPE(Reshape)

namespace {

const QString kBudget = QStringLiteral("what one sync reads");
const QString kStale = QStringLiteral("more songs than its scan status counts");

// N1-FLAKE: no row's own wait. Every row ends by itself (an honest pass when done, an endless server at its fake's ceiling),
// so this wait is only a backstop: long, so that no runner's speed decides a row.
// N-1L: 240 s, under QtTest's own 300 s limit for one function, so that a row that hangs fails with its own
// words, not the watchdog's.
std::optional<SyncReport> syncOnce(const Server &server, Catalogue &catalogue, int ms = 600000)
{
    Sync sync(server, &catalogue);
    // (LOAD-LOCKS) No row here is about RM-TIMEOUT, and the fake builds its answers (200,000 entries in one) on
    // this thread, so a loaded machine can keep a request silent past the 10 s bound: 60 s here. The whole wait is
    // over twice the slowest row (45 s unloaded) at the slowdown a loaded gate showed (2.1 times).
    sync.setTimeoutMs(60000);
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QElapsedTimer t;
    t.start();
    while (!report && t.elapsed() < ms)
        QTest::qWait(10);
    return report;
}

// Changes the object at `outer` of every answer of `endpoint`.
Reshape edit(const QString &endpoint, const QString &outer, const Change &change)
{
    return [=](const QString &e, QJsonObject *body) {
        if (e != endpoint)
            return;
        QJsonObject o = body->value(outer).toObject();
        change(&o);
        body->insert(outer, o);
    };
}

// Changes the first entry of the list at outer/key of every answer of `endpoint`.
Reshape first(const QString &endpoint, const QString &outer, const QString &key, const Change &change)
{
    return edit(endpoint, outer, [=](QJsonObject *o) {
        QJsonArray list = o->value(key).toArray();
        if (list.isEmpty())
            return;
        QJsonObject entry = list.first().toObject();
        change(&entry);
        list.replace(0, entry);
        o->insert(key, list);
    });
}

// The first entry of the list at outer/key becomes `value`, whatever it is.
Reshape firstIs(const QString &endpoint, const QString &outer, const QString &key, const QJsonValue &value)
{
    return edit(endpoint, outer, [=](QJsonObject *o) {
        QJsonArray list = o->value(key).toArray();
        if (list.isEmpty())
            return;
        list.replace(0, value);
        o->insert(key, list);
    });
}

Reshape whole(const QString &endpoint, const QString &outer, const QJsonValue &value)
{
    return [=](const QString &e, QJsonObject *body) {
        if (e == endpoint)
            body->insert(outer, value);
    };
}

// Past `ceiling` answers, the answer is `failed` (code 0): a client with no bound ends there, well past
// where a bounded one must have stopped, instead of growing without end (round 3's red run: 4 GB).
void ceiling(QJsonObject *body, int answered, int ceiling)
{
    if (answered <= ceiling)
        return;
    body->insert(QStringLiteral("status"), QStringLiteral("failed"));
    body->insert(QStringLiteral("error"), QJsonObject { { QStringLiteral("code"), 0 }, { QStringLiteral("message"), QStringLiteral("the test's ceiling") } });
}

Change put(const QString &key, const QJsonValue &value)
{
    return [=](QJsonObject *o) { o->insert(key, value); };
}

Change drop(const QString &key)
{
    return [=](QJsonObject *o) { o->remove(key); };
}

// A fake with `songs` songs in albums of ten and two playlists, p1 and p2, of two songs each.
void library(FakeSubsonic &fake, int songs)
{
    fake.fill(songs);
    for (const char *id : { "p1", "p2" }) {
        FakeSubsonic::Playlist p;
        p.id = QString::fromLatin1(id);
        p.name = p.id;
        p.songIds = { QStringLiteral("s1"), QStringLiteral("s2") };
        fake.playlists.append(p);
    }
}

struct Held {
    int songs = 0, albums = 0, playlists = 0;
    QStringList p1, p2;
    bool operator==(const Held &o) const
    {
        return songs == o.songs && albums == o.albums && playlists == o.playlists && p1 == o.p1 && p2 == o.p2;
    }
};

Held held(const Catalogue &c)
{
    return { c.songCount(), c.albumCount(), c.playlistCount(), c.playlistSongs(QStringLiteral("p1")),
        c.playlistSongs(QStringLiteral("p2")) };
}

}

class RemoteSyncRound4Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void everyLossCellIsRefused_data();
    void everyLossCellIsRefused();
    void aLyingCountDoesNotRaiseTheBound();
    void aPlaylistFloodEnds();
    void theAnswersBytesAreBounded();
    void onePerPageEndsAtTheRequestLimit();
    void shortSongPagesLoseNothing();
    void shortAlbumPagesLoseNothing();
    void anEarlyEmptyPageRemovesNothing();
    void aCountBelowWhatIsSentHasItsOwnWords();
    void albumsPastTheSongsOnAShortPage();
    void theReportCountsPlaylistsRemovedAndEmptied();
    void theOwnersSizeCompletes();
    void aStaleLowCountWithShortPagesRemovesNothing();
    void theEntryBudgetsEdge_data();
    void theEntryBudgetsEdge();
    void anAnswerOver16MiBIsNotRead_data();
    void anAnswerOver16MiBIsNotRead();
    void aHeldPassEmptiesNoPlaylist();

private:
    QTemporaryDir m_dir;
    int m_files = 0;
    QString freshPath() { return m_dir.filePath(QStringLiteral("remote-%1.db").arg(++m_files)); }
};

void RemoteSyncRound4Test::initTestCase()
{
    QVERIFY(m_dir.isValid());
}

void RemoteSyncRound4Test::init()
{
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); // RM-ONLY, as tests/CMakeLists.txt sets it
}

void RemoteSyncRound4Test::everyLossCellIsRefused_data()
{
    QTest::addColumn<Reshape>("reshape");
    const QString scan = QStringLiteral("getScanStatus"), status = QStringLiteral("scanStatus");
    const QString s3 = QStringLiteral("search3"), r3 = QStringLiteral("searchResult3"), song = QStringLiteral("song");
    const QString al = QStringLiteral("getAlbumList2"), l2 = QStringLiteral("albumList2"), album = QStringLiteral("album");
    const QString pls = QStringLiteral("getPlaylists"), lists = QStringLiteral("playlists"), pl = QStringLiteral("playlist");
    const QString one = QStringLiteral("getPlaylist"), entry = QStringLiteral("entry");
    // getScanStatus (500 songs: under the songs' bound, so only the shape can refuse these)
    QTest::newRow("scanStatus null") << whole(scan, status, QJsonValue::Null);
    QTest::newRow("scanStatus {}") << whole(scan, status, QJsonObject());
    QTest::newRow("scanning a string") << edit(scan, status, put(QStringLiteral("scanning"), QStringLiteral("false")));
    QTest::newRow("count a string") << edit(scan, status, put(QStringLiteral("count"), QStringLiteral("500")));
    QTest::newRow("count absent") << edit(scan, status, drop(QStringLiteral("count")));
    QTest::newRow("count below 0") << edit(scan, status, put(QStringLiteral("count"), -1));
    QTest::newRow("count not whole") << edit(scan, status, put(QStringLiteral("count"), 500.5));
    QTest::newRow("lastScan a number") << edit(scan, status, put(QStringLiteral("lastScan"), 7));
    // search3: each entry, and each field it is read for
    QTest::newRow("a song a bare string") << firstIs(s3, r3, song, QStringLiteral("s0"));
    QTest::newRow("a song null") << firstIs(s3, r3, song, QJsonValue::Null);
    QTest::newRow("song id empty") << first(s3, r3, song, put(QStringLiteral("id"), QString()));
    QTest::newRow("song id not whole") << first(s3, r3, song, put(QStringLiteral("id"), 1.5));
    QTest::newRow("song id a list") << first(s3, r3, song, put(QStringLiteral("id"), QJsonArray()));
    QTest::newRow("song title a number") << first(s3, r3, song, put(QStringLiteral("title"), 5));
    QTest::newRow("song year a string") << first(s3, r3, song, put(QStringLiteral("year"), QStringLiteral("2001")));
    QTest::newRow("song size a string") << first(s3, r3, song, put(QStringLiteral("size"), QStringLiteral("9")));
    QTest::newRow("song starred a number") << first(s3, r3, song, put(QStringLiteral("starred"), 1));
    QTest::newRow("song albumId a list") << first(s3, r3, song, put(QStringLiteral("albumId"), QJsonArray()));
    QTest::newRow("song albumArtists a string") << first(s3, r3, song, put(QStringLiteral("albumArtists"), QStringLiteral("x")));
    QTest::newRow("song albumArtists names a number")
        << first(s3, r3, song, put(QStringLiteral("albumArtists"), QJsonArray { QJsonObject { { QStringLiteral("name"), 3 } } }));
    // getAlbumList2
    QTest::newRow("an album a bare string") << firstIs(al, l2, album, QStringLiteral("a0"));
    QTest::newRow("album id empty") << first(al, l2, album, put(QStringLiteral("id"), QString()));
    QTest::newRow("album name a number") << first(al, l2, album, put(QStringLiteral("name"), 5));
    QTest::newRow("album year a string") << first(al, l2, album, put(QStringLiteral("year"), QStringLiteral("2001")));
    // getPlaylists: a playlist skipped is a playlist removed
    QTest::newRow("a listed playlist with no id") << first(pls, lists, pl, drop(QStringLiteral("id")));
    QTest::newRow("a listed playlist a bare string") << firstIs(pls, lists, pl, QStringLiteral("p1"));
    QTest::newRow("a listed playlist id empty") << first(pls, lists, pl, put(QStringLiteral("id"), QString()));
    // getPlaylist: the playlist asked for, its fields, its entries
    QTest::newRow("playlist {}") << whole(one, pl, QJsonObject());
    QTest::newRow("playlist with no id") << edit(one, pl, drop(QStringLiteral("id")));
    QTest::newRow("playlist with another id") << edit(one, pl, put(QStringLiteral("id"), QStringLiteral("p9")));
    QTest::newRow("playlist name a number") << edit(one, pl, put(QStringLiteral("name"), 5));
    QTest::newRow("playlist readonly a string") << edit(one, pl, put(QStringLiteral("readonly"), QStringLiteral("no")));
    QTest::newRow("entry an object") << edit(one, pl, put(entry, QJsonObject { { QStringLiteral("id"), QStringLiteral("s1") } }));
    QTest::newRow("entry null") << edit(one, pl, put(entry, QJsonValue::Null));
    QTest::newRow("entry a string") << edit(one, pl, put(entry, QStringLiteral("x")));
    QTest::newRow("an entry with no id") << first(one, pl, entry, drop(QStringLiteral("id")));
    QTest::newRow("an entry a bare string") << firstIs(one, pl, entry, QStringLiteral("s1"));
}

void RemoteSyncRound4Test::everyLossCellIsRefused()
{
    // INVENTORY.md: an answer of any other shape, field by field, stops the pass; nothing is stored,
    // removed or replaced, and the playlists keep their entries.
    QFETCH(Reshape, reshape);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    const auto baseline = syncOnce(server, catalogue);
    QVERIFY(baseline && baseline->completed);
    const Held before = held(catalogue);
    QCOMPARE(before.songs, 500);
    QCOMPARE(before.playlists, 2);
    QCOMPARE(before.p1.size(), 2);
    fake.reshape = reshape;
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report.has_value());
    QVERIFY2(!report->completed, "a pass over an answer of another shape completed");
    QCOMPARE(report->removed, 0);
    QCOMPARE(report->playlistsRemoved, 0);
    QVERIFY(held(catalogue) == before);
}

void RemoteSyncRound4Test::aLyingCountDoesNotRaiseTheBound()
{
    // RM-BUDGET: a count of 2,147,483,647 and a new id on every page end at 200,000 entries (the review:
    // 4,474 requests and 2.8 GB in 30 s).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(10);
    auto next = std::make_shared<int>(0);
    const Reshape count = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), 2147483647));
    fake.reshape = [next, count](const QString &e, QJsonObject *body) {
        count(e, body);
        if (e != QLatin1String("search3"))
            return;
        QJsonArray page;
        for (int i = 0; i < 1000; ++i)
            page.append(QJsonObject { { QStringLiteral("id"), QStringLiteral("n%1").arg((*next)++) } });
        body->insert(QStringLiteral("searchResult3"), QJsonObject { { QStringLiteral("song"), page } });
        ceiling(body, *next / 1000, 210);
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    const qsizetype pages = fake.requestsTo(QStringLiteral("search3")).size();
    QVERIFY2(report.has_value(), qPrintable(QStringLiteral("no end after %1 pages").arg(pages)));
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(kBudget), qPrintable(report->refused));
    QVERIFY2(pages <= 201, qPrintable(QString::number(pages)));
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound4Test::aPlaylistFloodEnds()
{
    // RM-BUDGET: playlist entries count too (the review: 4.2 GB in 30 s, nothing bounding playlists).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(50);
    for (int i = 0; i < 10; ++i) {
        FakeSubsonic::Playlist p;
        p.id = QStringLiteral("p%1").arg(i);
        p.name = p.id;
        fake.playlists.append(p);
    }
    auto lists = std::make_shared<int>(0);
    const Reshape flood = edit(QStringLiteral("getPlaylist"), QStringLiteral("playlist"), [](QJsonObject *o) {
        QJsonArray entries;
        for (int i = 0; i < 100000; ++i)
            entries.append(QJsonObject { { QStringLiteral("id"), QStringLiteral("s1") } });
        o->insert(QStringLiteral("entry"), entries);
    });
    fake.reshape = [lists, flood](const QString &e, QJsonObject *body) {
        flood(e, body);
        if (e == QLatin1String("getPlaylist"))
            ceiling(body, ++*lists, 4);
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    const qsizetype asked = fake.requestsTo(QStringLiteral("getPlaylist")).size();
    QVERIFY2(report.has_value(), qPrintable(QStringLiteral("no end after %1 playlists").arg(asked)));
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(kBudget), qPrintable(report->refused));
    QVERIFY2(asked <= 3, qPrintable(QString::number(asked)));
    QCOMPARE(catalogue.playlistCount(), 0);
}

void RemoteSyncRound4Test::theAnswersBytesAreBounded()
{
    // RM-BUDGET: 128 MiB of answers in one pass, whatever the counts: pages of about 10 MB end by the 14th.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(10);
    auto next = std::make_shared<int>(0);
    const QString title(10000, QLatin1Char('x'));
    const Reshape count = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), 2147483647));
    fake.reshape = [next, count, title](const QString &e, QJsonObject *body) {
        count(e, body);
        if (e != QLatin1String("search3"))
            return;
        QJsonArray page;
        for (int i = 0; i < 1000; ++i)
            page.append(QJsonObject { { QStringLiteral("id"), QStringLiteral("b%1").arg((*next)++) }, { QStringLiteral("title"), title } });
        body->insert(QStringLiteral("searchResult3"), QJsonObject { { QStringLiteral("song"), page } });
        ceiling(body, *next / 1000, 16);
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    const qsizetype pages = fake.requestsTo(QStringLiteral("search3")).size();
    QVERIFY2(report.has_value(), qPrintable(QStringLiteral("no end after %1 pages").arg(pages)));
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(kBudget), qPrintable(report->refused));
    QVERIFY2(pages <= 14, qPrintable(QString::number(pages)));
}

void RemoteSyncRound4Test::onePerPageEndsAtTheRequestLimit()
{
    // RM-BUDGET: a short page is asked on (round 4), so a server sending one new song a page is stopped by
    // the request limit, not by its own count.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(10);
    auto next = std::make_shared<int>(0);
    const Reshape count = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), 100000));
    fake.reshape = [next, count](const QString &e, QJsonObject *body) {
        count(e, body);
        if (e != QLatin1String("search3"))
            return;
        const QJsonArray page { QJsonObject { { QStringLiteral("id"), QStringLiteral("o%1").arg((*next)++) } } };
        body->insert(QStringLiteral("searchResult3"), QJsonObject { { QStringLiteral("song"), page } });
        ceiling(body, *next, 2050);
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY2(report.has_value(), qPrintable(QStringLiteral("no end after %1 requests").arg(fake.requests.size())));
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(kBudget), qPrintable(report->refused));
    QVERIFY2(fake.requests.size() <= 2000, qPrintable(QString::number(fake.requests.size())));
}

void RemoteSyncRound4Test::shortSongPagesLoseNothing()
{
    // RM-SYNC round 4: a short page ends the songs only once the songs read reach the count. A server
    // that pages by 500 for 1,000 asked is read whole (the review: 2,000 of 2,500 removed).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    QVERIFY(syncOnce(server, catalogue)->completed);
    fake.reshape = edit(QStringLiteral("search3"), QStringLiteral("searchResult3"), [](QJsonObject *o) {
        QJsonArray list = o->value(QStringLiteral("song")).toArray();
        while (list.size() > 500)
            list.removeLast();
        o->insert(QStringLiteral("song"), list);
    });
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(report->removed, 0);
    QVERIFY(!report->removalsHeld);
    QCOMPARE(catalogue.songCount(), 2500);
    QVERIFY(catalogue.track(QStringLiteral("s2499")).has_value());
}

void RemoteSyncRound4Test::shortAlbumPagesLoseNothing()
{
    // RM-SYNC round 4: only an empty page ends the albums; a server that caps them lower than 500 loses none.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 2500); // 250 albums
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    QVERIFY(syncOnce(server, catalogue)->completed);
    QCOMPARE(catalogue.albumCount(), 250);
    fake.reshape = edit(QStringLiteral("getAlbumList2"), QStringLiteral("albumList2"), [](QJsonObject *o) {
        QJsonArray list = o->value(QStringLiteral("album")).toArray();
        while (list.size() > 100)
            list.removeLast();
        o->insert(QStringLiteral("album"), list);
    });
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(catalogue.albumCount(), 250);
}

void RemoteSyncRound4Test::anEarlyEmptyPageRemovesNothing()
{
    // RM-SYNC round 4: a pass that completes having read fewer songs than the count removes nothing (no
    // song, album or playlist), and says so.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    QVERIFY(syncOnce(server, catalogue)->completed);
    const Held before = held(catalogue);
    fake.playlists.removeFirst(); // p1 gone from the server: still not removed by this pass
    auto pages = std::make_shared<int>(0);
    fake.reshape = [pages](const QString &e, QJsonObject *body) {
        if (e == QLatin1String("search3") && ++*pages >= 2)
            body->insert(QStringLiteral("searchResult3"), QJsonObject()); // empty from the second page
        if (e == QLatin1String("getAlbumList2"))
            body->insert(QStringLiteral("albumList2"), QJsonObject()); // and no albums
    };
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QVERIFY(report->removalsHeld);
    QCOMPARE(report->removed, 0);
    QCOMPARE(report->playlistsRemoved, 0);
    QVERIFY(held(catalogue) == before);
}

void RemoteSyncRound4Test::aCountBelowWhatIsSentHasItsOwnWords()
{
    // RM-SYNC round 4: the songs' bound is checked after every page, a short last one too (the review's
    // F10a: 1,500 songs with a count of 0 completed), and it says why.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(1500);
    fake.reshape = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), 0));
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QVERIFY2(report->refused.contains(kStale), qPrintable(report->refused));
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound4Test::albumsPastTheSongsOnAShortPage()
{
    // RM-SYNC round 4: the albums' bound after every page, a short last one too (the review's F10b: 600
    // albums and no songs completed).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(0);
    for (int i = 0; i < 600; ++i) {
        FakeSubsonic::Album a;
        a.id = QStringLiteral("x%1").arg(i);
        a.name = a.id;
        fake.albums.append(a);
    }
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QCOMPARE(catalogue.albumCount(), 0);
}

void RemoteSyncRound4Test::theReportCountsPlaylistsRemovedAndEmptied()
{
    // The report: `removed` counts songs; `playlistsRemoved` counts playlists removed or emptied.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    const auto baseline = syncOnce(server, catalogue);
    QVERIFY(baseline && baseline->completed);
    QVERIFY(!baseline->removalsHeld);
    QCOMPARE(baseline->playlistsRemoved, 0);
    fake.playlists.removeFirst(); // p1 removed
    fake.playlists.first().songIds.clear(); // p2 emptied
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(report->removed, 0);
    QCOMPARE(report->playlistsRemoved, 2);
    QCOMPARE(catalogue.playlistCount(), 1);
    QVERIFY(catalogue.playlistSongs(QStringLiteral("p2")).isEmpty());
}

void RemoteSyncRound4Test::theOwnersSizeCompletes()
{
    // The bounds against an honest server of the owner's size: about 16,000 songs, 1,600 albums, and
    // playlists of 500 songs each.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(16000);
    for (int i = 0; i < 5; ++i) {
        FakeSubsonic::Playlist p;
        p.id = QStringLiteral("p%1").arg(i);
        p.name = p.id;
        for (int j = 0; j < 500; ++j)
            p.songIds.append(QStringLiteral("s%1").arg(i * 500 + j));
        fake.playlists.append(p);
    }
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QVERIFY2(report->completed, qPrintable(report->refused));
    QVERIFY(!report->removalsHeld);
    QCOMPARE(catalogue.songCount(), 16000);
    QCOMPARE(catalogue.albumCount(), 1600);
    QCOMPARE(catalogue.playlistCount(), 5);
    // 16 full pages, then the empty one that ends them (a full last page is asked on, as in round 1).
    QCOMPARE(fake.requestsTo(QStringLiteral("search3")).size(), 17);
}

void RemoteSyncRound4Test::aStaleLowCountWithShortPagesRemovesNothing()
{
    // N-1L, RM-SYNC: once a short song page has not ended the songs, only an empty page ends them. A count
    // of 2,000 for 2,500 songs, in pages of 500 for 1,000 asked, is read whole and removes nothing (the N-1
    // review: count 19,000 of 20,000 removed 1,000).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    QVERIFY(syncOnce(server, catalogue)->completed);
    const Reshape count = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), 2000));
    const Reshape pages = edit(QStringLiteral("search3"), QStringLiteral("searchResult3"), [](QJsonObject *o) {
        QJsonArray list = o->value(QStringLiteral("song")).toArray();
        while (list.size() > 500)
            list.removeLast();
        o->insert(QStringLiteral("song"), list);
    });
    fake.reshape = [count, pages](const QString &e, QJsonObject *body) {
        count(e, body);
        pages(e, body);
    };
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(report->removed, 0);
    QCOMPARE(catalogue.songCount(), 2500);
    QVERIFY(catalogue.track(QStringLiteral("s2499")).has_value());
}

void RemoteSyncRound4Test::theEntryBudgetsEdge_data()
{
    QTest::addColumn<int>("songs");
    QTest::addColumn<bool>("completes");
    QTest::newRow("200,000 entries") << 200000 << true;
    QTest::newRow("200,001 entries") << 200001 << false;
}

void RemoteSyncRound4Test::theEntryBudgetsEdge()
{
    // N-1L, RM-BUDGET: 200,000 entries are read; the 200,001st is not (the review's M2b). Id-only songs in
    // pages of 1,000, the count as sent, no album and no playlist: the songs are every entry.
    QFETCH(int, songs);
    QFETCH(bool, completes);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(0);
    auto sent = std::make_shared<int>(0);
    const Reshape count = edit(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), put(QStringLiteral("count"), songs));
    fake.reshape = [sent, songs, count](const QString &e, QJsonObject *body) {
        count(e, body);
        if (e != QLatin1String("search3"))
            return;
        QJsonArray page;
        while (page.size() < 1000 && *sent < songs)
            page.append(QJsonObject { { QStringLiteral("id"), QStringLiteral("e%1").arg((*sent)++) } });
        body->insert(QStringLiteral("searchResult3"), QJsonObject { { QStringLiteral("song"), page } });
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QCOMPARE(report->completed, completes);
    if (completes) {
        QCOMPARE(catalogue.songCount(), 200000);
    } else {
        QVERIFY2(report->refused.contains(kBudget), qPrintable(report->refused));
        QCOMPARE(catalogue.songCount(), 0);
    }
}

void RemoteSyncRound4Test::anAnswerOver16MiBIsNotRead_data()
{
    QTest::addColumn<qint64>("pad");
    QTest::addColumn<bool>("completes");
    QTest::newRow("15 MiB") << qint64(15) * 1024 * 1024 << true;
    QTest::newRow("17 MiB") << qint64(17) * 1024 * 1024 << false;
}

void RemoteSyncRound4Test::anAnswerOver16MiBIsNotRead()
{
    // N-1L, RM-SIZE: 16 MiB, not 64 (parsing costs about 15 times an answer's size: the review measured a
    // 63 MiB answer past 1 GB). Every answer is padded; a pass of a few answers of 15 MiB stays inside the
    // budget's 128 MiB.
    QFETCH(qint64, pad);
    QFETCH(bool, completes);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.padBytes = pad;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QVERIFY2(report->completed == completes, qPrintable(report->refused));
    QCOMPARE(catalogue.songCount(), completes ? 5 : 0);
}

void RemoteSyncRound4Test::aHeldPassEmptiesNoPlaylist()
{
    // N-1L, RM-SYNC: a held pass removes nothing, and empties no playlist: p1, empty on the server, keeps
    // its entries, and the report counts no playlist (the review's M1b, M1c). A read playlist that still has
    // entries is stored as read (p2).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    library(fake, 2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    QVERIFY(syncOnce(server, catalogue)->completed);
    fake.playlists[0].songIds.clear();
    fake.playlists[1].songIds = { QStringLiteral("s3"), QStringLiteral("s1") };
    auto pages = std::make_shared<int>(0);
    fake.reshape = [pages](const QString &e, QJsonObject *body) {
        if (e == QLatin1String("search3") && ++*pages >= 2)
            body->insert(QStringLiteral("searchResult3"), QJsonObject()); // empty from the second page
    };
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report && report->completed);
    QVERIFY(report->removalsHeld);
    QCOMPARE(report->playlistsRemoved, 0);
    QCOMPARE(catalogue.playlistSongs(QStringLiteral("p1")), QStringList({ QStringLiteral("s1"), QStringLiteral("s2") }));
    QCOMPARE(catalogue.playlistSongs(QStringLiteral("p2")), QStringList({ QStringLiteral("s3"), QStringLiteral("s1") }));
}

QTEST_MAIN(RemoteSyncRound4Test)
#include "tst_remote_sync_r4.moc"
