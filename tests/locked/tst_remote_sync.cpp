// LOCKED ACCEPTANCE TEST (N-1: the remote catalogue and its sync). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to
// be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-x). Design: logs/design-14-navidrome.md §1, §6, §7. Every
// request goes to the fake server in this process (tests/support/fakesubsonic.h); LINUXBEE_REMOTE_ONLY is
// 127.0.0.1 for every test (RM-ONLY), so a client that tried to reach anything else would be refused
// before it connected. No real server is ever contacted.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

#include "support/fakesubsonic.h"
#include "remote/remote.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QStringList g_messages;
void keep(QtMsgType, const QMessageLogContext &, const QString &message)
{
    g_messages.append(message);
}

// Runs one sync to its end and gives its report (nullopt: no report within `ms`).
std::optional<SyncReport> syncOnce(const Server &server, Catalogue &catalogue, int timeoutMs = 0, int ms = 30000)
{
    Sync sync(server, &catalogue);
    if (timeoutMs > 0)
        sync.setTimeoutMs(timeoutMs);
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QElapsedTimer t;
    t.start();
    while (!report && t.elapsed() < ms)
        QTest::qWait(10);
    return report;
}

const LibraryTrack *find(const QList<LibraryTrack> &tracks, const QString &path)
{
    for (const LibraryTrack &t : tracks)
        if (t.path == path)
            return &t;
    return nullptr;
}

}

class RemoteSyncTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void theUriSaysWhatIsRemote();
    void aSyncFillsTheCatalogue();
    void everyPageIsFetched();
    void theRequestsCarryTheKeyAndNothingElse();
    void anInterruptedSyncRemovesNothing();
    void aCompletedSyncRemovesWhatIsGone();
    void aRefusedKeyIsNotTriedAgain();
    void anotherHostIsRefusedBeforeAnyConnection();
    void plainHttpOnlyOnLoopbackAndTheTailnet();
    void aServerThatDoesNotAnswerTimesOut();
    void theKeyIsWrittenNowhere();

private:
    QTemporaryDir m_dir;
    int m_files = 0;
    QString freshPath() { return m_dir.filePath(QStringLiteral("remote-%1.db").arg(++m_files)); }
};

void RemoteSyncTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    // RM-ONLY: as tests/CMakeLists.txt sets it for every test; set here too, so this file alone is safe.
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
}

void RemoteSyncTest::theUriSaysWhatIsRemote()
{
    // RM-URI
    QCOMPARE(songUri(QStringLiteral("k1"), QStringLiteral("abc-123")), QStringLiteral("navidrome://k1/song/abc-123"));
    QVERIFY(isRemote(QStringLiteral("navidrome://k1/song/abc-123")));
    QVERIFY(!isRemote(QStringLiteral("/srv/music/a.flac")));
    QVERIFY(!isRemote(QStringLiteral("/navidrome:/x"))); // a local path that only looks like one
    QVERIFY(!isRemote(QString()));
    const auto parts = parseSongUri(QStringLiteral("navidrome://k1/song/abc-123"));
    QVERIFY(parts.has_value());
    QCOMPARE(parts->first, QStringLiteral("k1"));
    QCOMPARE(parts->second, QStringLiteral("abc-123"));
    QVERIFY(!parseSongUri(QStringLiteral("/srv/music/b.flac")).has_value());
}

void RemoteSyncTest::aSyncFillsTheCatalogue()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(3, 2); // s0, s1 in a0; s2 in a1
    fake.songs[0].userRating = 4;
    fake.songs[1].starred = true;
    fake.songs[2].genre = QStringLiteral("Folk");
    fake.songs[2].playCount = 7;
    fake.playlists.append({ QStringLiteral("p1"), QStringLiteral("Mine"), QStringLiteral("linuxbee-test"),
        QStringLiteral("2026-12-09T03:00:00Z"), false, { QStringLiteral("s2"), QStringLiteral("s0"), QStringLiteral("s2") } });
    Catalogue catalogue;
    QString error;
    QVERIFY2(catalogue.open(freshPath(), QStringLiteral("k1"), &error), qPrintable(error));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QVERIFY2(report->completed, qPrintable(report->refused));
    QCOMPARE(report->songs, 3);
    QCOMPARE(report->albums, 2);
    QCOMPARE(report->playlists, 1);
    QCOMPARE(catalogue.songCount(), 3);
    QCOMPARE(catalogue.albumCount(), 2);
    QCOMPARE(catalogue.playlistCount(), 1);
    // RM-PLAYLIST: the songs in order, a song twice kept twice.
    QCOMPARE(catalogue.playlistSongs(QStringLiteral("p1")),
        QStringList({ QStringLiteral("s2"), QStringLiteral("s0"), QStringLiteral("s2") }));
    // RM-TRACK: how a song becomes a LibraryTrack.
    const QList<LibraryTrack> tracks = catalogue.tracks();
    QCOMPARE(tracks.size(), 3);
    const LibraryTrack *t0 = find(tracks, QStringLiteral("navidrome://k1/song/s0"));
    const LibraryTrack *t1 = find(tracks, QStringLiteral("navidrome://k1/song/s1"));
    const LibraryTrack *t2 = find(tracks, QStringLiteral("navidrome://k1/song/s2"));
    QVERIFY(t0 && t1 && t2);
    QCOMPARE(t0->category, QStringLiteral("Remote"));
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("Song 0") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Artist")), QStringList { QStringLiteral("Artist 0") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Album")), QStringList { QStringLiteral("Album 0") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Album Artist")), QStringList { QStringLiteral("Artist 0") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Track#")), QStringList { QStringLiteral("1") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Disc#")), QStringList { QStringLiteral("1") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Year")), QStringList { QStringLiteral("2000") });
    QCOMPARE(t0->tags.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    QVERIFY(!t0->tags.fields.contains(QStringLiteral("Love")));
    QCOMPARE(t1->tags.fields.value(QStringLiteral("Love")), QStringList { QStringLiteral("L") });
    QVERIFY(!t1->tags.fields.contains(QStringLiteral("Rating"))); // no rating: no entry (R-FIELDS)
    QCOMPARE(t2->tags.fields.value(QStringLiteral("Genre")), QStringList { QStringLiteral("Folk") });
    QVERIFY(!t0->tags.fields.contains(QStringLiteral("Genre")));
    QCOMPARE(t2->playCount, 7);
    QCOMPARE(t0->tags.audio.durationMs, 180000);
    QCOMPARE(t0->tags.audio.bitrateKbps, 900);
    QCOMPARE(t0->tags.audio.sampleRateHz, 44100);
    QCOMPARE(t0->tags.audio.channels, 2);
    QCOMPARE(t0->tags.format, QStringLiteral("flac"));
    QCOMPARE(t0->sizeBytes, qint64(20000000));
    QVERIFY(!t0->missing);
    const auto one = catalogue.track(QStringLiteral("s2"));
    QVERIFY(one.has_value());
    QCOMPARE(one->path, QStringLiteral("navidrome://k1/song/s2"));
    QVERIFY(!catalogue.track(QStringLiteral("nope")).has_value());
}

void RemoteSyncTest::everyPageIsFetched()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(catalogue.songCount(), 2500);
    QCOMPARE(catalogue.albumCount(), 250);
    // RM-SYNC: search3 with an empty query, pages of 1000, no artists or albums in them.
    const QList<FakeSubsonic::Request> pages = fake.requestsTo(QStringLiteral("search3"));
    QCOMPARE(pages.size(), 3);
    for (int i = 0; i < 3; ++i) {
        QCOMPARE(pages[i].query.queryItemValue(QStringLiteral("query")), QString());
        QCOMPARE(pages[i].query.queryItemValue(QStringLiteral("songCount")), QStringLiteral("1000"));
        QCOMPARE(pages[i].query.queryItemValue(QStringLiteral("songOffset")), QString::number(i * 1000));
        QCOMPARE(pages[i].query.queryItemValue(QStringLiteral("artistCount")), QStringLiteral("0"));
        QCOMPARE(pages[i].query.queryItemValue(QStringLiteral("albumCount")), QStringLiteral("0"));
    }
    QCOMPARE(fake.requestsTo(QStringLiteral("getAlbumList2")).first().query.queryItemValue(QStringLiteral("size")),
        QStringLiteral("500"));
}

void RemoteSyncTest::theRequestsCarryTheKeyAndNothingElse()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    QVERIFY(!fake.requests.isEmpty());
    for (const FakeSubsonic::Request &r : std::as_const(fake.requests)) {
        // RM-AUTH: the API key, and none of the other credentials (Navidrome answers 43 to both).
        QCOMPARE(r.query.queryItemValue(QStringLiteral("apiKey")), fake.key);
        for (const char *other : { "u", "p", "t", "s" })
            QVERIFY2(!r.query.hasQueryItem(QString::fromLatin1(other)), other);
        QCOMPARE(r.query.queryItemValue(QStringLiteral("c")), QStringLiteral("linuxBee")); // no version in it
        QVERIFY(!r.query.queryItemValue(QStringLiteral("v")).isEmpty());
        QCOMPARE(r.query.queryItemValue(QStringLiteral("f")), QStringLiteral("json"));
        QVERIFY2(r.userAgent.startsWith("linuxBee/"), r.userAgent.constData());
    }
}

void RemoteSyncTest::anInterruptedSyncRemovesNothing()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    fake.fill(1200); // the server now has fewer
    fake.cutSearchPage = 1; // and the second page is cut off
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QVERIFY(!report->completed);
    QVERIFY(!report->refused.isEmpty());
    QCOMPARE(report->removed, 0);
    QCOMPARE(catalogue.songCount(), 2500); // RM-SYNC: nothing removed for an absence seen in part
}

void RemoteSyncTest::aCompletedSyncRemovesWhatIsGone()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    Catalogue catalogue;
    const QString path = freshPath();
    QVERIFY(catalogue.open(path, QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    fake.fill(2400);
    fake.songs[0].title = QStringLiteral("Retitled");
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && report->completed);
    QCOMPARE(report->removed, 100);
    QCOMPARE(catalogue.songCount(), 2400);
    QCOMPARE(catalogue.albumCount(), 240);
    QVERIFY(!catalogue.track(QStringLiteral("s2450")).has_value());
    QCOMPARE(catalogue.track(QStringLiteral("s0"))->tags.fields.value(QStringLiteral("Title")),
        QStringList { QStringLiteral("Retitled") });
    // It is kept: a catalogue opened again on the same file has it.
    Catalogue again;
    QVERIFY(again.open(path, QStringLiteral("k1"), nullptr));
    QCOMPARE(again.songCount(), 2400);
}

void RemoteSyncTest::aRefusedKeyIsNotTriedAgain()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server wrong { QStringLiteral("k1"), fake.url(), QStringLiteral("nds_WrongKey00000000000000") };
    Sync sync(wrong, &catalogue);
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QTRY_VERIFY_WITH_TIMEOUT(report.has_value(), 10000);
    QVERIFY(!report->completed);
    QCOMPARE(report->refused, QStringLiteral("Navidrome refused the key."));
    QVERIFY(sync.refusedByServer());
    const qsizetype sent = fake.requests.size();
    QCOMPARE(sent, qsizetype(1)); // RM-AUTH: nothing after the refusal, not even the rest of this sync
    report.reset();
    sync.start(); // a second start with the same key asks nothing (five failures lock the user out)
    QTRY_VERIFY_WITH_TIMEOUT(report.has_value(), 10000);
    QCOMPARE(report->refused, QStringLiteral("Navidrome refused the key."));
    QTest::qWait(200);
    QCOMPARE(fake.requests.size(), sent);
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncTest::anotherHostIsRefusedBeforeAnyConnection()
{
    // RM-ONLY: https to 192.0.2.1 (TEST-NET-1, assigned to no machine): RM-HTTP lets it through; only
    // RM-ONLY stops it (AMENDED by N-1 round 2: it was a tailnet address, which a broken RM-ONLY would
    // have reached for),
    // and it must stop it at once, before a connection is tried (which would take its timeout).
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QElapsedTimer t;
    t.start();
    const auto report = syncOnce({ QStringLiteral("k1"), QUrl(QStringLiteral("https://192.0.2.1")),
                                     QStringLiteral("nds_AnyKey000000000000000000") },
        catalogue, 0, 5000);
    QVERIFY(report.has_value());
    QVERIFY(t.elapsed() < 1000);
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(QStringLiteral("192.0.2.1")), qPrintable(report->refused));
}

void RemoteSyncTest::plainHttpOnlyOnLoopbackAndTheTailnet()
{
    // RM-HTTP, judged with RM-ONLY out of the way for this row (put back at its end).
    qunsetenv("LINUXBEE_REMOTE_ONLY");
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://127.0.0.1:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://localhost:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://100.101.102.103:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://[fd7a:115c:a1e0::1]:4533"))));
    // AMENDED by N-1 round 2: a name needs https, *.ts.net included (a name can resolve anywhere).
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://music.example-tail.ts.net:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("https://music.example.org"))));
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://music.example.org:4533"))));
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://192.0.2.1:4533"))));
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://100.128.0.1:4533")))); // just past 100.64.0.0/10
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://100.63.255.254:4533")))); // just before it
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://evil-ts.net:4533")))); // not a ts.net name
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("ftp://127.0.0.1"))));
    // A sync to a plain-HTTP address that is not allowed is refused before any connection.
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QElapsedTimer t;
    t.start();
    const auto report = syncOnce({ QStringLiteral("k1"), QUrl(QStringLiteral("http://192.0.2.1:4533")),
                                     QStringLiteral("nds_AnyKey000000000000000000") },
        catalogue, 0, 5000);
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
    QVERIFY(report.has_value());
    QVERIFY(t.elapsed() < 1000);
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(QStringLiteral("https")), qPrintable(report->refused));
}

void RemoteSyncTest::aServerThatDoesNotAnswerTimesOut()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.delayMs = 3000;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QElapsedTimer t;
    t.start();
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 300, 10000);
    QVERIFY(report.has_value());
    QVERIFY2(t.elapsed() < 2500, qPrintable(QString::number(t.elapsed())));
    QVERIFY(!report->completed);
    QCOMPARE(report->refused, QStringLiteral("Navidrome did not answer."));
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncTest::theKeyIsWrittenNowhere()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    fake.playlists.append({ QStringLiteral("p1"), QStringLiteral("Mine"), QStringLiteral("linuxbee-test"),
        QStringLiteral("2026-12-09T03:00:00Z"), false, { QStringLiteral("s1") } });
    QTemporaryDir own;
    QVERIFY(own.isValid());
    g_messages.clear();
    const QtMessageHandler before = qInstallMessageHandler(keep);
    {
        Catalogue catalogue;
        QVERIFY(catalogue.open(own.filePath(QStringLiteral("remote.db")), QStringLiteral("k1"), nullptr));
        QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
        fake.authError = 44; // a refusal, whose words must not carry the key either
        syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    }
    qInstallMessageHandler(before);
    // RM-SECRET: in no file the catalogue made (the database and anything beside it) ...
    const QByteArray secret = fake.key.toUtf8();
    const QStringList files = QDir(own.path()).entryList(QDir::Files | QDir::Hidden);
    QVERIFY(!files.isEmpty());
    for (const QString &name : files) {
        QFile f(own.filePath(name));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY2(!f.readAll().contains(secret), qPrintable(name));
    }
    // ... and in no message the program printed.
    for (const QString &m : std::as_const(g_messages))
        QVERIFY2(!m.contains(fake.key), "a message holds the key");
}

QTEST_MAIN(RemoteSyncTest)
#include "tst_remote_sync.moc"
