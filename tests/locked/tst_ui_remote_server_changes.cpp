// LOCKED ACCEPTANCE TEST (N-5b round 2: what plays follows the server list at once). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed
// to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAY, the window's source, as round 2 words it). The N-5b review
// removed a server in Preferences and a new play still reached it, with its key, until a restart or a
// refresh: the window's snapshot was rebuilt only after a sync. serverListChanges() is told of every add and
// remove, and the window rebuilds the snapshot from it.
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "preferences/navidromepage.h"
#include "remote/servers.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

}

class RemoteServerChangesTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void anAddAndARemoveAreTold();
    void aRemoveOnThePageIsTold();
    void anAddOnThePageIsTold();
};

void RemoteServerChangesTest::anAddAndARemoveAreTold()
{
    QTemporaryDir dir;
    QSettings settings(dir.filePath(s(u"s.ini")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerList list(&settings, &keys);
    QSignalSpy told(remote::serverListChanges(), &remote::ServerListChanges::changed);
    remote::ServerEntry added;
    QCOMPARE(list.add(QUrl(s(u"http://127.0.0.1:4533")), s(u"nds_ChangesKey00000000000"), &added), QString());
    QCOMPARE(told.count(), 1);
    QCOMPARE(list.remove(added.key), QString());
    QCOMPARE(told.count(), 2);
}

void RemoteServerChangesTest::aRemoveOnThePageIsTold()
{
    // Preferences > Navidrome: Remove is told before the page says it is done.
    QTemporaryDir dir;
    QSettings settings(dir.filePath(s(u"s.ini")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerEntry added;
    QCOMPARE(remote::ServerList(&settings, &keys).add(QUrl(s(u"http://127.0.0.1:4533")),
                 s(u"nds_ChangesKey00000000000"), &added),
        QString());
    ui::NavidromePage page(&settings, &keys);
    page.load();
    QListWidget *servers = page.findChild<QListWidget *>(s(u"servers"));
    QTRY_COMPARE_WITH_TIMEOUT(servers->count(), 1, 5000);
    QSignalSpy told(remote::serverListChanges(), &remote::ServerListChanges::changed);
    servers->setCurrentRow(0);
    page.findChild<QPushButton *>(s(u"remove"))->click();
    QTRY_VERIFY_WITH_TIMEOUT(told.count() >= 1, 5000);
    QVERIFY(remote::ServerList(&settings, &keys).servers().isEmpty());
}

void RemoteServerChangesTest::anAddOnThePageIsTold()
{
    QTemporaryDir dir;
    QSettings settings(dir.filePath(s(u"s.ini")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    ui::NavidromePage page(&settings, &keys);
    page.load();
    QSignalSpy told(remote::serverListChanges(), &remote::ServerListChanges::changed);
    page.findChild<QLineEdit *>(s(u"address"))->setText(fake.url().toString());
    page.findChild<QLineEdit *>(s(u"apiKey"))->setText(fake.key);
    page.findChild<QPushButton *>(s(u"add"))->click();
    QTRY_COMPARE_WITH_TIMEOUT(page.findChild<QListWidget *>(s(u"servers"))->count(), 1, 10000);
    QVERIFY(told.count() >= 1);
}

QTEST_MAIN(RemoteServerChangesTest)
#include "tst_ui_remote_server_changes.moc"
