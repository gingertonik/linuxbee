// LOCKED ACCEPTANCE TEST (N-9d: the window syncs a server that is back). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-REACH, RM-STATE, RM-AUTH). Every request goes to the fake (RM-ONLY is 127.0.0.1).
#include <QAction>
#include <QJsonObject>
#include <QListWidget>
#include <QMenu>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QSet>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

#include <functional>

#include "support/fakesubsonic.h"
#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "playlists/playliststore.h"
#include "preferences/navidromepage.h"
#include "remote/reach.h"
#include "remote/remote.h"
#include "remote/servers.h"
#include "shell/libraryshell.h"
#include "shell/remoteshell.h"
#include "tracklist/tracklistmodel.h"
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// The window's commands that change a file, its tags, or the library: off for any remote track.
const QStringList kWriteCommands {
    QStringLiteral("file.editTags"), QStringLiteral("file.delete"), QStringLiteral("file.organise"),
    QStringLiteral("tools.convert"), QStringLiteral("tools.tagging.capitalise"),
    QStringLiteral("tools.tagging.inferFromFilename"), QStringLiteral("tools.tagging.removeTags"),
    QStringLiteral("tools.tagging.renumber"), QStringLiteral("tools.tagging.searchReplace"),
    QStringLiteral("track.addToPlaylist"), QStringLiteral("track.sendToAudiobooks"),
    QStringLiteral("track.sendToInbox"), QStringLiteral("track.sendToMusic"),
};
// (N-5c) on for a remote selection, as for a local one; N-4 had them off until N-5.
const QStringList kPlayCommands { QStringLiteral("track.playNow"), QStringLiteral("track.queueNext"),
    QStringLiteral("track.queueLast") };

struct Rig {
    QTemporaryDir dir;
    QString local;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    remote::MemoryKeyStore keys;
    ActionRegistry actions;
    MainWindow window;
    QObject standIns; // implements, for the rig, what the window's other shells do
    std::unique_ptr<LibraryShell> shell;
    std::unique_ptr<RemoteShell> remoteShell;
    QDateTime now = QDateTime(QDate(2026, 12, 9), QTime(3, 0), QTimeZone::UTC);

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        local = dir.path() + QStringLiteral("/music/a.flac");
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), local))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        if (library->addFile(local, QStringLiteral("Music"), now) == 0)
            QTest::qFail("could not add a fixture", __FILE__, __LINE__);
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    void addServer(const FakeSubsonic &fake, const QString &apiKey = {})
    {
        remote::ServerList list(&settings, &keys);
        const QString words = list.add(fake.url(), apiKey.isEmpty() ? fake.key : apiKey);
        if (!words.isEmpty())
            QTest::qFail(qPrintable(QStringLiteral("server not kept: ") + words), __FILE__, __LINE__);
    }
    void start(int timeoutMs = 0)
    {
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.confirm = [](const QString &) { return true; };
        shell = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, hooks);
        for (const QString &id : kWriteCommands + kPlayCommands
                + QStringList { QStringLiteral("file.remove"), QStringLiteral("edit.find"), QStringLiteral("edit.preferences") })
            if (!actions.isImplemented(id))
                actions.implement(id, &standIns, [] { });
        remoteShell = std::make_unique<RemoteShell>(shell.get(), &settings, &keys, made(QStringLiteral("data")));
        if (timeoutMs > 0)
            remoteShell->setTimeoutMs(timeoutMs);
    }
    bool syncAndWait(int count = 1)
    {
        QSignalSpy spy(remoteShell.get(), &RemoteShell::synced);
        remoteShell->syncAll();
        for (int i = 0; i < 1500 && spy.count() < count; ++i)
            QTest::qWait(10);
        return spy.count() == count;
    }
    QAction *action(const QString &id) { return actions.action(id); }
    remote::ServerEntry::State state()
    {
        remote::ServerList list(&settings, &keys);
        return list.servers().value(0).state;
    }
    QList<qint64> shownIds()
    {
        QList<qint64> out;
        for (int row = 0; row < shell->model()->rowCount(); ++row)
            out.append(shell->model()->trackId(row));
        return out;
    }
    QStringList onAmong(const QStringList &ids)
    {
        QStringList on;
        for (const QString &id : ids)
            if (QAction *a = action(id); a && a->isEnabled())
                on.append(id);
        on.sort();
        return on;
    }
    bool refreshWait(int ms = 600)
    {
        QSignalSpy spy(remoteShell.get(), &RemoteShell::synced);
        action(QStringLiteral("view.refresh"))->trigger();
        for (int i = 0; i < ms / 10 && spy.count() < 1; ++i)
            QTest::qWait(10);
        return spy.count() == 1;
    }
    QStringList offAmong(const QStringList &ids)
    {
        QStringList off;
        for (const QString &id : ids)
            if (QAction *a = action(id); !a || !a->isEnabled())
                off.append(id);
        return off;
    }
};

}

namespace {

// The rig, with a Reach given to the remote shell, tried every 200 ms.
struct Tried : Rig {
    FakeSubsonic fake;
    remote::Reach reach;
    std::unique_ptr<QSignalSpy> synced;
    QList<bool> stateThen; // whether it was not reached, at the moment of each synced()
    bool begin(bool down)
    {
        if (!fake.listen())
            return false;
        fake.fill(30);
        if (down)
            fake.pre = [](const FakeSubsonic::Request &) { return -1; };
        addServer(fake);
        reach.setEveryMs(200);
        reach.setTimeoutMs(1000);
        reach.setServers({ { s(u"n1"), fake.url(), fake.key } });
        start(1000);
        remoteShell->setReach(&reach);
        synced = std::make_unique<QSignalSpy>(remoteShell.get(), &RemoteShell::synced);
        QObject::connect(remoteShell.get(), &RemoteShell::synced, &reach,
            [this](const QString &key, bool) { stateThen.append(reach.notReached(key)); });
        return true;
    }
    int asked(const char16_t *endpoint) const { return int(fake.requestsTo(s(endpoint)).size()); }
};

}

class RemoteShellReachTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aSyncThatGotNoAnswerIsMadeWhenTheServerIsBack();
    void aSyncThatWasMadeIsNotMadeAgain();
    void aRefusalIsMarkedAndNothingFollows();
    void aSyncByHandClearsIt();
    void withNoReachNothingChanges();
};

void RemoteShellReachTest::aSyncThatGotNoAnswerIsMadeWhenTheServerIsBack()
{
    // RM-REACH: the server is down at the start. Once it answers a try, the check and the sync that were due are made,
    // once, by themselves.
    Tried r;
    QVERIFY(r.begin(true));
    r.remoteShell->syncAll();
    QTRY_COMPARE(r.synced->size(), 1);
    QCOMPARE(r.synced->first().at(1).toBool(), false);
    QCOMPARE(r.stateThen, QList<bool> { true }); // the check told it before synced()
    QCOMPARE(r.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): Navidrome did not answer. Showing what was synced before."));
    const int before = r.asked(u"ping"); // the check's own
    QTRY_VERIFY(r.asked(u"ping") >= before + 2);
    QCOMPARE(r.synced->size(), 1); // a try is no sync, and says nothing
    QCOMPARE(r.asked(u"search3"), 0);
    r.fake.pre = nullptr;
    QTRY_COMPARE(r.synced->size(), 2);
    QCOMPARE(r.synced->last(), (QVariantList { s(u"n1"), true }));
    QCOMPARE(r.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 30 songs."));
    QVERIFY(!r.reach.notReached(s(u"n1")));
    const qsizetype asked = r.fake.requests.size();
    QTest::qWait(700);
    QCOMPARE(r.fake.requests.size(), asked);
    QCOMPARE(r.synced->size(), 2);
}

void RemoteShellReachTest::aSyncThatWasMadeIsNotMadeAgain()
{
    // RM-REACH: the sync completed; later a play got no answer. When the server is back no sync is due.
    Tried r;
    QVERIFY(r.begin(false));
    r.remoteShell->syncAll();
    QTRY_COMPARE(r.synced->size(), 1);
    QCOMPARE(r.synced->first().at(1).toBool(), true);
    const int syncs = r.asked(u"search3");
    QSignalSpy back(&r.reach, &remote::Reach::back);
    r.reach.noAnswer(s(u"n1"));
    QTRY_COMPARE(back.size(), 1);
    QTest::qWait(400);
    QCOMPARE(r.synced->size(), 1);
    QCOMPARE(r.asked(u"search3"), syncs);
}

void RemoteShellReachTest::aRefusalIsMarkedAndNothingFollows()
{
    // RM-REACH, RM-STATE: back, the server refuses the key at the try: marked and said, and asked nothing more.
    Tried r;
    QVERIFY(r.begin(false));
    r.remoteShell->syncAll();
    QTRY_COMPARE(r.synced->size(), 1);
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    QVERIFY(r.shell->navigator()->selectNode(s(u"remote:n1")));
    QVERIFY(r.refreshWait(3000)); // a sync with no answer: one is due
    QCOMPARE(r.stateThen, (QList<bool> { false, true })); // the sync too
    r.fake.pre = nullptr;
    r.fake.authError = 40;
    QTRY_COMPARE(r.state(), remote::ServerEntry::State::Refused);
    QCOMPARE(r.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): Navidrome refused the key."));
    const qsizetype asked = r.fake.requests.size();
    QTest::qWait(700);
    QCOMPARE(r.fake.requests.size(), asked);
    QVERIFY(!r.reach.notReached(s(u"n1")));
}

void RemoteShellReachTest::aSyncByHandClearsIt()
{
    // RM-REACH: View > Refresh, answered, before the next try: reached, and that one sync is all there is.
    Tried r;
    QVERIFY(r.begin(true));
    r.remoteShell->syncAll();
    QTRY_COMPARE(r.synced->size(), 1);
    r.reach.setServers({});
    r.reach.setEveryMs(3000);
    r.reach.setServers({ { s(u"n1"), r.fake.url(), r.fake.key } });
    r.reach.noAnswer(s(u"n1")); // the wait begins anew, a long one
    r.fake.pre = nullptr;
    QVERIFY(r.shell->navigator()->selectNode(s(u"remote:n1")));
    QVERIFY(r.refreshWait(3000));
    QVERIFY(!r.reach.notReached(s(u"n1")));
    QTest::qWait(500);
    QCOMPARE(r.synced->size(), 2);
    QCOMPARE(r.synced->last().at(1).toBool(), true);
}

void RemoteShellReachTest::withNoReachNothingChanges()
{
    // A shell that was given none works as before.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(r.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 30 songs."));
}

QTEST_MAIN(RemoteShellReachTest)
#include "tst_ui_remote_reach.moc"
