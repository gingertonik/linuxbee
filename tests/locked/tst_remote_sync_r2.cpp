// LOCKED ACCEPTANCE TEST (N-1 round 2: what the review of N-1 found). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-TIMEOUT, RM-SIZE, RM-SYNC, RM-SCAN, RM-AUTH, RM-ONLY, RM-STORE,
// RM-SECRET, as round 2 words them). The review: logs/review-fix-n1-review.md. Every request goes to the
// fake server in this process; LINUXBEE_REMOTE_ONLY is 127.0.0.1 (RM-ONLY). No real server is contacted.
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <optional>

#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QStringList g_messages;
void keep(QtMsgType, const QMessageLogContext &, const QString &message)
{
    g_messages.append(message);
}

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

}

class RemoteSyncRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void aDrippingAnswerEndsAtTheTimeout();
    void aServerThatIgnoresTheOffsetEnds();
    void anAnswerPastTheCapIsNotRead();
    void aCatalogueGoneDuringASyncIsNotAsked();
    void aLibraryChangedDuringASyncRemovesNothing();
    void aScanningServerChangesNothing();
    void anOkAnswerOfTheWrongShapeIsNotAnEmptyLibrary();
    void everyRefusalCodeRefusesTheKey();
    void theKeyIsInNoAddress();
    void aRedirectIsNotFollowed();
    void anEmptyOnlyListIsThisMachine();
    void aNameNeedsHttps();
    void theCatalogueIsTheOwnersOnly();
    void aCutAnswerIsSaidSo();
    void noErrorPrintsTheKey();

private:
    QTemporaryDir m_dir;
    int m_files = 0;
    QString freshPath() { return m_dir.filePath(QStringLiteral("remote-%1.db").arg(++m_files)); }
};

void RemoteSyncRound2Test::initTestCase()
{
    QVERIFY(m_dir.isValid());
}

void RemoteSyncRound2Test::init()
{
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); // RM-ONLY, as tests/CMakeLists.txt sets it
}

void RemoteSyncRound2Test::aDrippingAnswerEndsAtTheTimeout()
{
    // RM-TIMEOUT: a stall limit alone restarts at every byte; the whole answer must come in time.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.dripMs = 100;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QElapsedTimer t;
    t.start();
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 1500, 20000);
    QVERIFY(report.has_value());
    QVERIFY2(t.elapsed() < 4000, qPrintable(QString::number(t.elapsed())));
    QVERIFY(!report->completed);
    QCOMPARE(report->refused, QStringLiteral("Navidrome did not answer."));
}

void RemoteSyncRound2Test::aServerThatIgnoresTheOffsetEnds()
{
    // RM-SYNC: a full page with no song not read before ends the sync; it is not asked for ever.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    fake.ignoreOffset = true;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 0, 15000);
    QVERIFY(report.has_value());
    QVERIFY(!report->completed);
    QVERIFY(fake.requestsTo(QStringLiteral("search3")).size() <= 3);
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound2Test::anAnswerPastTheCapIsNotRead()
{
    // RM-SIZE: an answer over 64 MiB is not read on.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.padBytes = qint64(65) * 1024 * 1024;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 20000, 30000);
    QVERIFY(report.has_value());
    QVERIFY(!report->completed);
    QVERIFY(!report->refused.isEmpty());
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound2Test::aCatalogueGoneDuringASyncIsNotAsked()
{
    // A catalogue destroyed while its sync waits for an answer: the report comes, and nothing touches it.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.delayMs = 300;
    auto catalogue = std::make_unique<Catalogue>();
    QVERIFY(catalogue->open(freshPath(), QStringLiteral("k1"), nullptr));
    Sync sync({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue.get());
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QTest::qWait(100);
    catalogue.reset();
    QTRY_VERIFY_WITH_TIMEOUT(report.has_value(), 15000);
    QVERIFY(!report->completed);
    QCOMPARE(report->songs, 0);
}

void RemoteSyncRound2Test::aLibraryChangedDuringASyncRemovesNothing()
{
    // RM-SCAN: the server's library changed between the first page and the last (its last scan moved):
    // the pages do not add up to one library, so nothing is stored and nothing removed.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    fake.afterSearchPage = [&fake](int page) {
        if (page != 0)
            return;
        fake.songs.remove(0, 50); // a scan removed 50 songs: the later pages shift by 50
        fake.lastScan = QStringLiteral("2026-12-17T09:00:00Z");
    };
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report.has_value());
    QVERIFY(!report->completed);
    QCOMPARE(report->removed, 0);
    QCOMPARE(catalogue.songCount(), 2500);
    QVERIFY(catalogue.track(QStringLiteral("s1000")).has_value()); // skipped by the shift, still kept
}

void RemoteSyncRound2Test::aScanningServerChangesNothing()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    fake.fill(10);
    fake.scanning = true;
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QCOMPARE(catalogue.songCount(), 30);
}

void RemoteSyncRound2Test::anOkAnswerOfTheWrongShapeIsNotAnEmptyLibrary()
{
    // An `ok` answer with no searchResult3 is not an empty library: the sync is cut, nothing removed.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    fake.searchAnswerWithoutResult = true;
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QCOMPARE(report->removed, 0);
    QCOMPARE(catalogue.songCount(), 2500);
}

void RemoteSyncRound2Test::everyRefusalCodeRefusesTheKey()
{
    // RM-AUTH: 40 to 44 are all a key or a way of signing in that is not taken.
    for (int code : { 40, 41, 42, 43, 44 }) {
        FakeSubsonic fake;
        QVERIFY(fake.listen());
        fake.authError = code;
        Catalogue catalogue;
        QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
        Sync sync({ QStringLiteral("k1"), fake.url(), fake.key }, &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
        sync.start();
        QTRY_VERIFY_WITH_TIMEOUT(report.has_value(), 10000);
        QVERIFY2(report->refused == QStringLiteral("Navidrome refused the key."), qPrintable(QString::number(code)));
        QVERIFY(sync.refusedByServer());
        QCOMPARE(fake.requests.size(), qsizetype(1));
    }
}

void RemoteSyncRound2Test::theKeyIsInNoAddress()
{
    // RM-AUTH, round 2 (formPost): every request is a POST whose form holds the key; no address holds it.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    QVERIFY(!fake.requests.isEmpty());
    for (const FakeSubsonic::Request &r : std::as_const(fake.requests)) {
        QCOMPARE(r.method, QByteArray("POST"));
        QVERIFY2(!r.urlQuery.hasQueryItem(QStringLiteral("apiKey")), qPrintable(r.endpoint));
        QCOMPARE(r.query.queryItemValue(QStringLiteral("apiKey")), fake.key);
    }
}

void RemoteSyncRound2Test::aRedirectIsNotFollowed()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.redirect = true;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QCOMPARE(fake.requests.size(), qsizetype(1));
    QVERIFY(fake.requestsTo(QStringLiteral("elsewhere")).isEmpty());
}

void RemoteSyncRound2Test::anEmptyOnlyListIsThisMachine()
{
    // RM-ONLY, round 2: set and empty is this machine only, not "anything". The other host is
    // 192.0.2.1 (TEST-NET-1, assigned to no machine): code that let it through would reach nothing.
    qputenv("LINUXBEE_REMOTE_ONLY", "");
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed);
    QElapsedTimer t;
    t.start();
    const auto report = syncOnce({ QStringLiteral("k1"), QUrl(QStringLiteral("https://192.0.2.1")),
                                     QStringLiteral("nds_AnyKey000000000000000000") },
        catalogue, 0, 5000);
    QVERIFY(report.has_value());
    QVERIFY(t.elapsed() < 1000);
    QVERIFY(!report->completed);
}

void RemoteSyncRound2Test::aNameNeedsHttps()
{
    // RM-HTTP, round 2: a name could resolve anywhere, so plain http is for loopback and tailnet
    // addresses only; a *.ts.net name needs https.
    qunsetenv("LINUXBEE_REMOTE_ONLY");
    QVERIFY(!httpAllowed(QUrl(QStringLiteral("http://music.example-tail.ts.net:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("https://music.example-tail.ts.net"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://100.101.102.103:4533"))));
    QVERIFY(httpAllowed(QUrl(QStringLiteral("http://localhost:4533"))));
}

void RemoteSyncRound2Test::theCatalogueIsTheOwnersOnly()
{
    // RM-STORE, round 2: the file, and a folder the catalogue makes, are the owner's alone.
    const QString path = m_dir.filePath(QStringLiteral("made/sub/remote.db"));
    Catalogue catalogue;
    QVERIFY(catalogue.open(path, QStringLiteral("k1"), nullptr));
    const QFileDevice::Permissions others = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
        | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
    QCOMPARE(QFileInfo(path).permissions() & others, QFileDevice::Permissions());
    QCOMPARE(QFileInfo(m_dir.filePath(QStringLiteral("made/sub"))).permissions() & others, QFileDevice::Permissions());
}

void RemoteSyncRound2Test::aCutAnswerIsSaidSo()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    fake.truncateBody = true;
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue);
    QVERIFY(report && !report->completed);
    QCOMPARE(report->refused, QStringLiteral("Navidrome's answer was cut short."));
}

void RemoteSyncRound2Test::noErrorPrintsTheKey()
{
    // RM-SECRET: on every way a sync can fail, no message holds the key.
    g_messages.clear();
    const QtMessageHandler before = qInstallMessageHandler(keep);
    const QString key = QStringLiteral("nds_FakeKeyForTests0000000");
    for (int fault = 0; fault < 5; ++fault) {
        FakeSubsonic fake;
        QVERIFY(fake.listen());
        fake.fill(5);
        if (fault == 0)
            fake.cutSearchPage = 0;
        else if (fault == 1)
            fake.delayMs = 2000;
        else if (fault == 2)
            fake.redirect = true;
        else if (fault == 3)
            fake.truncateBody = true;
        else
            fake.authError = 44;
        Catalogue catalogue;
        QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
        syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 500, 10000);
    }
    qInstallMessageHandler(before);
    for (const QString &m : std::as_const(g_messages))
        QVERIFY2(!m.contains(key), "a message holds the key");
}

QTEST_MAIN(RemoteSyncRound2Test)
#include "tst_remote_sync_r2.moc"
