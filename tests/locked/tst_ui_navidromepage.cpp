// LOCKED ACCEPTANCE TEST (N-2, RM-PAGE: Preferences > Navidrome). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to
// be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PAGE). The page is driven through its widgets, found by the
// object names the header promises. The key store is MemoryKeyStore, the settings an ini file of the
// test's own, the server the fake (RM-ONLY is 127.0.0.1).
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "support/fakesubsonic.h"
#include "preferences/navidromepage.h"

using namespace linuxbee;
using linuxbee::test::FakeSubsonic;

namespace {

struct Rig {
    QTemporaryDir dir;
    QSettings settings { dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat };
    remote::MemoryKeyStore keys;
    ui::NavidromePage page { &settings, &keys };
    QLineEdit *address() { return page.findChild<QLineEdit *>(QStringLiteral("address")); }
    QLineEdit *apiKey() { return page.findChild<QLineEdit *>(QStringLiteral("apiKey")); }
    QPushButton *add() { return page.findChild<QPushButton *>(QStringLiteral("add")); }
    QPushButton *remove() { return page.findChild<QPushButton *>(QStringLiteral("remove")); }
    QListWidget *servers() { return page.findChild<QListWidget *>(QStringLiteral("servers")); }
    QLabel *status() { return page.findChild<QLabel *>(QStringLiteral("status")); }
    bool whole() { return address() && apiKey() && add() && remove() && servers() && status(); }
    void typeIn(const QString &a, const QString &k)
    {
        address()->setText(a);
        apiKey()->setText(k);
        add()->click();
    }
};

}

class NavidromePageTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void thePageAndItsParts();
    void aServerThatAnswersIsAdded();
    void aRefusedKeyIsNotKept();
    void aServerThatDoesNotAnswerIsKeptAndSaidSo();
    void noKeyringNothingKept();
    void removeForgetsIt();
};

void NavidromePageTest::thePageAndItsParts()
{
    Rig r;
    QCOMPARE(r.page.title(), QStringLiteral("Navidrome"));
    QVERIFY(r.whole());
    QCOMPARE(r.apiKey()->echoMode(), QLineEdit::Password); // RM-PAGE: the key is shown as dots
    QVERIFY(!r.page.isModified());
    QCOMPARE(r.page.apply(), QString());
}

void NavidromePageTest::aServerThatAnswersIsAdded()
{
    Rig r;
    QVERIFY(r.whole());
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    QCOMPARE(r.servers()->item(0)->text(), fake.url().toString());
    QCOMPARE(r.status()->text(), QStringLiteral("Navidrome 0.65.0 (fake) answered."));
    QCOMPARE(r.keys.secrets.size(), 1);
    QCOMPARE(r.keys.secrets.first(), fake.key);
    QVERIFY(r.apiKey()->text().isEmpty()); // the key leaves the field once kept
    // Shown again by a fresh page on the same settings.
    ui::NavidromePage again(&r.settings, &r.keys);
    again.load();
    QListWidget *list = again.findChild<QListWidget *>(QStringLiteral("servers"));
    QVERIFY(list);
    QCOMPARE(list->count(), 1);
}

void NavidromePageTest::aRefusedKeyIsNotKept()
{
    Rig r;
    QVERIFY(r.whole());
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), QStringLiteral("nds_Wrong000000000000000000"));
    QTRY_COMPARE_WITH_TIMEOUT(r.status()->text(), QStringLiteral("Navidrome refused the key. Nothing was kept."), 10000);
    QCOMPARE(r.servers()->count(), 0);
    QVERIFY(r.keys.secrets.isEmpty());
    QCOMPARE(fake.requests.size(), 1); // one ask, no retry (RM-AUTH)
}

void NavidromePageTest::aServerThatDoesNotAnswerIsKeptAndSaidSo()
{
    Rig r;
    QVERIFY(r.whole());
    r.page.setCheckTimeoutMs(300);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.delayMs = 3000;
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    QCOMPARE(r.status()->text(), QStringLiteral("Kept. Navidrome did not answer; linuxBee will try again."));
    QCOMPARE(r.keys.secrets.size(), 1);
}

void NavidromePageTest::noKeyringNothingKept()
{
    Rig r;
    QVERIFY(r.whole());
    r.keys.unavailable = QStringLiteral("no keyring is running");
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(QStringLiteral("no keyring is running")), 10000);
    QVERIFY(r.status()->text().contains(QStringLiteral("Nothing was kept")));
    QCOMPARE(r.servers()->count(), 0);
    QCOMPARE(r.apiKey()->text(), fake.key); // left in the field, so nothing is lost by the refusal
    QCOMPARE(fake.requests.size(), qsizetype(0)); // RM-PAGE: refused before any request
}

void NavidromePageTest::removeForgetsIt()
{
    Rig r;
    QVERIFY(r.whole());
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    r.servers()->setCurrentRow(0);
    r.remove()->click();
    QTRY_COMPARE(r.servers()->count(), 0);
    QVERIFY(r.keys.secrets.isEmpty());
}

QTEST_MAIN(NavidromePageTest)
#include "tst_ui_navidromepage.moc"
