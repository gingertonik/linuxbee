// LOCKED ACCEPTANCE TEST (N-2 round 2: the key store's write comes before any request; RM-SAVE's address
// rules; what an HTTP answer means). Written by the planner, from the review's proposed test
// (logs/review-n2-r1/proposed/), not by the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-SAVE, RM-CHECK, RM-PAGE, round 2). The review found the window's
// key store (QtKeychain 0.18) says it can be used in every case it could make, so "refuse before any
// request" never fired: the stores here say they can be used, and refuse only the write or the removal,
// as a locked keyring does. Every request goes to the fake server in this process.
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

#include "preferences/navidromepage.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using linuxbee::test::FakeSubsonic;

namespace {

// Says it can be used; refuses every write (or every removal), as a locked keyring whose prompt was
// cancelled does.
class RefusingStore : public remote::MemoryKeyStore {
public:
    bool refuseWrites = true;
    bool refuseRemovals = false;
    int writes = 0;
    bool write(const QString &entry, const QString &secret, QString *error) override
    {
        ++writes;
        if (!refuseWrites)
            return MemoryKeyStore::write(entry, secret, error);
        if (error)
            *error = QStringLiteral("the keyring stayed locked");
        return false;
    }
    bool remove(const QString &entry, QString *error) override
    {
        if (!refuseRemovals)
            return MemoryKeyStore::remove(entry, error);
        if (error)
            *error = QStringLiteral("the keyring stayed locked");
        return false;
    }
};

bool fileHolds(const QString &path, const QByteArray &text)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) && f.readAll().contains(text);
}

struct Rig {
    QTemporaryDir dir;
    QSettings settings { dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat };
    remote::KeyStore *keys;
    ui::NavidromePage page;
    explicit Rig(remote::KeyStore *store)
        : keys(store)
        , page(&settings, store)
    {
    }
    QLineEdit *address() { return page.findChild<QLineEdit *>(QStringLiteral("address")); }
    QLineEdit *apiKey() { return page.findChild<QLineEdit *>(QStringLiteral("apiKey")); }
    QListWidget *servers() { return page.findChild<QListWidget *>(QStringLiteral("servers")); }
    QLabel *status() { return page.findChild<QLabel *>(QStringLiteral("status")); }
    bool whole() { return address() && apiKey() && servers() && status() && page.findChild<QPushButton *>(QStringLiteral("add")); }
    void typeIn(const QString &a, const QString &k)
    {
        address()->setText(a);
        apiKey()->setText(k);
        page.findChild<QPushButton *>(QStringLiteral("add"))->click();
    }
};

std::optional<std::pair<bool, QString>> checkOnce(const remote::Server &server, bool *unreachable, int timeoutMs = 0)
{
    remote::Check check(server);
    if (timeoutMs > 0)
        check.setTimeoutMs(timeoutMs);
    std::optional<std::pair<bool, QString>> out;
    QObject::connect(&check, &remote::Check::finished, &check,
        [&out](bool ok, bool, const QString &words) { out = std::make_pair(ok, words); });
    check.start();
    for (int i = 0; i < 1000 && !out; ++i)
        QTest::qWait(10);
    *unreachable = check.unreachable();
    return out;
}

}

class NavidromePageRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aStoreThatRefusesTheWriteHearsNoRequest();
    void anAddressHoldingASecretIsRefused();
    void aListedAddressIsRefused();
    void anHttpAnswerIsNotKept_data();
    void anHttpAnswerIsNotKept();
    void onlyNoConnectionIsUnreachable();
    void aRemovalTheStoreRefusesLeavesTheServer();
};

void NavidromePageRound2Test::aStoreThatRefusesTheWriteHearsNoRequest()
{
    // RM-PAGE round 2 (the review's FAIL, and its X1): the store says it can be used, then refuses the
    // write. No request is made, nothing is kept, the key stays in its field and is in no file.
    RefusingStore keys;
    Rig r(&keys);
    QVERIFY(r.whole());
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("Nothing was kept")), 10000);
    QVERIFY2(r.status()->text().contains(QStringLiteral("the keyring stayed locked")), qPrintable(r.status()->text()));
    QCOMPARE(r.servers()->count(), 0);
    QCOMPARE(r.apiKey()->text(), fake.key);
    QVERIFY(keys.writes >= 1);
    QTest::qWait(500); // a check started after the refusal would have reached the fake by now
    QCOMPARE(fake.requests.size(), qsizetype(0));
    r.settings.sync();
    QVERIFY(!fileHolds(r.settings.fileName(), fake.key.toUtf8()));
}

void NavidromePageRound2Test::anAddressHoldingASecretIsRefused()
{
    // RM-SAVE round 2: no user name, password, query or fragment; nothing kept, the secret in no file.
    QTemporaryDir dir;
    QSettings settings(dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerList list(&settings, &keys);
    const QString secret = QStringLiteral("nds_InTheAddress00000000000");
    for (const QString &a : { QStringLiteral("http://me:%1@127.0.0.1:4533").arg(secret),
             QStringLiteral("http://%1@127.0.0.1:4533").arg(secret),
             QStringLiteral("http://127.0.0.1:4533/?apiKey=%1").arg(secret),
             QStringLiteral("http://127.0.0.1:4533/#%1").arg(secret) }) {
        const QString words = list.add(QUrl(a), QStringLiteral("nds_Any000000000000000000000"));
        QVERIFY2(!words.isEmpty(), qPrintable(a));
        QVERIFY2(!words.contains(secret), qPrintable(words));
    }
    QVERIFY(list.servers().isEmpty());
    QVERIFY(keys.secrets.isEmpty());
    settings.sync();
    QVERIFY(!fileHolds(settings.fileName(), secret.toUtf8()));
    // A path is still an address (a server behind a proxy at /navidrome).
    QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1:4533/navidrome")), QStringLiteral("nds_Any000000000000000000000")),
        QString());
    // Through the page: no request.
    remote::MemoryKeyStore pageKeys;
    Rig r(&pageKeys);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    QUrl withSecret = fake.url();
    withSecret.setQuery(QStringLiteral("apiKey=%1").arg(secret));
    r.typeIn(withSecret.toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("Nothing was kept")), 10000);
    QTest::qWait(300);
    QCOMPARE(fake.requests.size(), qsizetype(0));
    QCOMPARE(r.servers()->count(), 0);
}

void NavidromePageRound2Test::aListedAddressIsRefused()
{
    // RM-SAVE round 2: one entry per address (a trailing slash, the case of the scheme and host, and the
    // default port aside); the second Add asks the server nothing.
    QTemporaryDir dir;
    QSettings settings(dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerList list(&settings, &keys);
    QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1/music")), QStringLiteral("nds_One0000000000000000000")), QString());
    for (const char *again : { "http://127.0.0.1/music", "http://127.0.0.1/music/", "HTTP://127.0.0.1:80/music" })
        QVERIFY2(!list.add(QUrl(QString::fromLatin1(again)), QStringLiteral("nds_Two0000000000000000000")).isEmpty(), again);
    QCOMPARE(list.servers().size(), 1);
    QCOMPARE(keys.secrets.size(), 1);
    // Another path or port on the same host is another server.
    QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1:4533/music")), QStringLiteral("nds_Three00000000000000000")), QString());
    remote::MemoryKeyStore pageKeys;
    Rig r(&pageKeys);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    const qsizetype asked = fake.requests.size();
    r.typeIn(fake.url().toString() + QLatin1Char('/'), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("Nothing was kept")), 10000);
    QTest::qWait(300);
    QCOMPARE(fake.requests.size(), asked);
    QCOMPARE(r.servers()->count(), 1);
    QCOMPARE(pageKeys.secrets.size(), 1);
}

void NavidromePageRound2Test::anHttpAnswerIsNotKept_data()
{
    QTest::addColumn<int>("code");
    for (int code : { 401, 403, 429, 500, 503 })
        QTest::newRow(qPrintable(QString::number(code))) << code;
}

void NavidromePageRound2Test::anHttpAnswerIsNotKept()
{
    // RM-CHECK round 2: an HTTP answer that is not Subsonic's is not "did not answer"; RM-PAGE keeps
    // nothing for it (a wrong key during Navidrome's lockout answers 429).
    QFETCH(int, code);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.httpStatus = code;
    bool unreachable = true;
    const auto r1 = checkOnce({ QStringLiteral("n1"), fake.url(), fake.key }, &unreachable);
    QVERIFY(r1.has_value());
    QVERIFY(!r1->first);
    QVERIFY(!unreachable);
    QCOMPARE(r1->second, QStringLiteral("Navidrome answered with HTTP %1.").arg(code));
    remote::MemoryKeyStore keys;
    Rig r(&keys);
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("Nothing was kept")), 10000);
    QVERIFY2(r.status()->text().contains(QStringLiteral("HTTP %1").arg(code)), qPrintable(r.status()->text()));
    QCOMPARE(r.servers()->count(), 0);
    QVERIFY(keys.secrets.isEmpty());
    QCOMPARE(r.apiKey()->text(), fake.key);
}

void NavidromePageRound2Test::onlyNoConnectionIsUnreachable()
{
    // RM-CHECK round 2: no connection, or no answer in time, is the one unreachable case.
    QTcpServer closed;
    QVERIFY(closed.listen(QHostAddress::LocalHost, 0));
    const quint16 port = closed.serverPort();
    closed.close();
    bool unreachable = false;
    const auto none = checkOnce({ QStringLiteral("n1"), QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port)),
                                    QStringLiteral("nds_Any000000000000000000000") },
        &unreachable);
    QVERIFY(none.has_value());
    QVERIFY(unreachable);
    QCOMPARE(none->second, QStringLiteral("Navidrome did not answer."));
    FakeSubsonic slow;
    QVERIFY(slow.listen());
    slow.delayMs = 3000;
    unreachable = false;
    const auto late = checkOnce({ QStringLiteral("n1"), slow.url(), slow.key }, &unreachable, 300);
    QVERIFY(late.has_value());
    QVERIFY(unreachable);
    FakeSubsonic fine;
    QVERIFY(fine.listen());
    unreachable = true;
    const auto answered = checkOnce({ QStringLiteral("n1"), fine.url(), fine.key }, &unreachable);
    QVERIFY(answered && answered->first);
    QVERIFY(!unreachable);
}

void NavidromePageRound2Test::aRemovalTheStoreRefusesLeavesTheServer()
{
    // RM-PAGE round 2: Remove that the store refuses leaves the server listed, and says why.
    RefusingStore keys;
    keys.refuseWrites = false;
    Rig r(&keys);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    keys.refuseRemovals = true;
    r.servers()->setCurrentRow(0);
    r.page.findChild<QPushButton *>(QStringLiteral("remove"))->click();
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("Nothing was removed")), 10000);
    QVERIFY(r.status()->text().contains(QStringLiteral("the keyring stayed locked")));
    QCOMPARE(r.servers()->count(), 1);
    QCOMPARE(keys.secrets.size(), 1);
}

QTEST_MAIN(NavidromePageRound2Test)
#include "tst_ui_navidromepage_r2.moc"
