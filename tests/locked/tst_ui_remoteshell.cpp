// LOCKED ACCEPTANCE TEST (N-4: the Navidrome servers in the window). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to
// be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-NODES, RM-WINDOW, RM-STATE). Design: logs/design-14-navidrome.md §3.
// The rig makes the library shell only; the commands the window's other shells implement (the tagging
// tools, convert, play) are implemented here by stand-ins, since a command nothing implements is off
// (H-IMPLEMENT) and the remote shell must be seen to turn them off, not find them off.
// The window is the real library shell over an in-memory library; the servers are kept through N-2's
// ServerList with a MemoryKeyStore; every request goes to the fake server (RM-ONLY is 127.0.0.1).
// Nothing plays in N-4: the play commands are off for remote tracks, and N-5 replaces that row.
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
// RM-WINDOW (N4-LOCKS): the commands that stay as their own shells leave them with a remote track
// selected: they act on no selected track (the player's controls, the window, the library as a whole)
// or open their own chooser. Every other command is off; one added to the catalogue later is off too.
const QStringList kReadOnlyCommands {
    QStringLiteral("controls.gain.album"), QStringLiteral("controls.gain.off"), QStringLiteral("controls.gain.track"),
    QStringLiteral("controls.mute"), QStringLiteral("controls.next"), QStringLiteral("controls.playPause"),
    QStringLiteral("controls.previous"), QStringLiteral("controls.repeat"), QStringLiteral("controls.shuffle"),
    QStringLiteral("controls.stop"), QStringLiteral("controls.stopAfterCurrent"), QStringLiteral("controls.volumeDown"),
    QStringLiteral("controls.volumeUp"), QStringLiteral("edit.find"), QStringLiteral("edit.preferences"),
    QStringLiteral("edit.selectAll"), QStringLiteral("file.addFiles"), QStringLiteral("file.library.import"),
    QStringLiteral("file.library.relink"), QStringLiteral("file.library.statistics"), QStringLiteral("file.playlists.import"),
    QStringLiteral("file.playlists.new"), QStringLiteral("file.playlists.newAuto"), QStringLiteral("file.quit"),
    QStringLiteral("file.scanFolders"), QStringLiteral("file.scanStop"), QStringLiteral("help.about"),
    QStringLiteral("help.online"), QStringLiteral("tools.rescanAll"), QStringLiteral("view.arrangePanels"),
    QStringLiteral("view.fullScreen"), QStringLiteral("view.miniPlayer"), QStringLiteral("view.navigator"),
    QStringLiteral("view.refresh"), QStringLiteral("view.rightPanel"), QStringLiteral("view.skins.add"),
    QStringLiteral("view.skins.choose"), QStringLiteral("view.skins.none"), QStringLiteral("view.statusBar"),
    // (N-5c) the play commands: they change no file, and a remote track plays (RM-PLAY)
    QStringLiteral("track.playNow"), QStringLiteral("track.queueNext"), QStringLiteral("track.queueLast"),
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

class RemoteShellTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void noServerNoNodeNoRequest();
    void aSyncedServerIsANodeWithItsPlaylists();
    void theLastCatalogueIsShownBeforeAnySync();
    void aRefusedKeyIsSaidAndTheNodeKept();
    void viewRefreshSyncsAgain();
    void writeCommandsAreOffAndPlayOnForRemoteTracks();
    void playingTracksShowsARemoteTrack();
    void aNotCheckedServerIsCheckedOnceBeforeItsSync();
    void aRefusedServerIsAskedNothingMore();
    void aHeldPassIsSaid();
    void thePageShowsEachServersState();
    void theCommandsComeBackForALocalSelection();
    void eachCatalogueIsReadOncePerNode();
    void everyCommandButTheReadOnlyOnesIsOff();
    void theContextMenuOffersNothingForARemoteTrack();
    void viewRefreshAsksARefusedServerNothing();
    void theHeldLineIsSaidExactlyWhenHeld();
    void aLibraryChangeReadsNoCatalogue();
};

void RemoteShellTest::noServerNoNodeNoRequest()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.start();
    r.remoteShell->syncAll();
    QTest::qWait(200);
    for (const QString &node : r.shell->navigator()->nodes())
        QVERIFY2(!node.startsWith(QStringLiteral("remote:")), qPrintable(node));
    QVERIFY(fake.requests.isEmpty());
}

void RemoteShellTest::aSyncedServerIsANodeWithItsPlaylists()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    FakeSubsonic::Playlist mix;
    mix.id = QStringLiteral("p1");
    mix.name = QStringLiteral("Mix");
    mix.songIds = { QStringLiteral("s5"), QStringLiteral("s2"), QStringLiteral("s9") };
    fake.playlists.append(mix);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    const QStringList nodes = r.shell->navigator()->nodes();
    QVERIFY2(nodes.contains(QStringLiteral("remote:n1")), qPrintable(nodes.join(u' ')));
    QVERIFY(nodes.contains(QStringLiteral("remote:n1/playlist:p1")));
    // RM-NODES: below the library and the playlists.
    QVERIFY(nodes.indexOf(QStringLiteral("remote:n1")) > nodes.indexOf(QStringLiteral("playing")));
    QCOMPARE(r.remoteShell->lastMessage(), QStringLiteral("Navidrome (127.0.0.1): 30 songs."));

    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    // RM-WINDOW: remote tracks have ids below 0, never a library track's, each its own.
    const QList<qint64> ids = r.shownIds();
    QCOMPARE(QSet<qint64>(ids.begin(), ids.end()).size(), 30);
    for (qint64 id : ids)
        QVERIFY(id < 0);

    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1/playlist:p1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 3);
    QVERIFY(r.shell->model()->givenOrder()); // a playlist shows in its own order (T-GIVEN)
    QCOMPARE(r.shell->shownPaths(),
        (QStringList { remote::songUri(s(u"n1"), s(u"s5")), remote::songUri(s(u"n1"), s(u"s2")),
            remote::songUri(s(u"n1"), s(u"s9")) }));
    // The same song has the same id in the server's node and in its playlist.
    QVERIFY(ids.contains(r.shell->model()->trackId(0)));
}

void RemoteShellTest::theLastCatalogueIsShownBeforeAnySync()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    // A new window on the same data, the server now silent: the node is there at once, from disk.
    r.remoteShell.reset();
    r.shell.reset();
    fake.delayMs = 5000;
    r.start(300);
    QTest::qWait(50);
    QVERIFY(r.shell->navigator()->nodes().contains(QStringLiteral("remote:n1")));
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    QSignalSpy spy(r.remoteShell.get(), &RemoteShell::synced);
    r.remoteShell->syncAll();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 10000);
    QCOMPARE(spy.first().at(1).toBool(), false);
    QCOMPARE(r.remoteShell->lastMessage(),
        QStringLiteral("Navidrome (127.0.0.1): Navidrome did not answer. Showing what was synced before."));
    QCOMPARE(r.shell->model()->rowCount(), 30);
}

void RemoteShellTest::aRefusedKeyIsSaidAndTheNodeKept()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    fake.authError = 44; // the owner revoked the key on the server
    const int before = fake.requests.size();
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), before + 1); // one ask (RM-AUTH)
    QCOMPARE(r.remoteShell->lastMessage(), QStringLiteral("Navidrome (127.0.0.1): Navidrome refused the key."));
    QVERIFY(r.shell->navigator()->nodes().contains(QStringLiteral("remote:n1")));
    // Until the key is changed in Preferences, a later sync asks nothing.
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), before + 1);
}

void RemoteShellTest::viewRefreshSyncsAgain()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    fake.fill(20);
    QSignalSpy spy(r.remoteShell.get(), &RemoteShell::synced);
    QVERIFY(r.action(s(u"view.refresh")));
    r.action(s(u"view.refresh"))->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 10000);
    QCOMPARE(spy.first().at(1).toBool(), true);
    QTRY_COMPARE(r.shell->model()->rowCount(), 20); // the shown node read again
    // On a library node, View > Refresh syncs nothing.
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("library:Music")));
    const int before = fake.requests.size();
    r.action(s(u"view.refresh"))->trigger();
    QTest::qWait(300);
    QCOMPARE(fake.requests.size(), before);
}

void RemoteShellTest::writeCommandsAreOffAndPlayOnForRemoteTracks()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    // A local track first: the commands are on (the check sees them change, not a window that is
    // always off).
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("library:Music")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 1);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QTRY_COMPARE(r.offAmong(kWriteCommands + kPlayCommands), QStringList());
    // Remote tracks: every write command off, and Remove from Library too; (N-5c) the play commands on.
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0), r.shell->model()->trackId(1) });
    QTRY_COMPARE(r.offAmong(kWriteCommands + QStringList { s(u"file.remove") }),
        kWriteCommands + QStringList { s(u"file.remove") });
    QCOMPARE(r.offAmong(kPlayCommands), QStringList());
    // Commands that change nothing stay on.
    QCOMPARE(r.offAmong({ s(u"view.refresh"), s(u"edit.find"), s(u"edit.preferences") }), QStringList());
}

void RemoteShellTest::playingTracksShowsARemoteTrack()
{
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    const QString uri = remote::songUri(QStringLiteral("n1"), QStringLiteral("s3"));
    const QString gone = remote::songUri(QStringLiteral("n1"), QStringLiteral("s999"));
    r.shell->setPlayingPaths({ r.local, uri, gone });
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("playing")));
    QTRY_COMPARE(r.shell->nodeTracks().size(), 2);
    const QList<LibraryTrack> shown = r.shell->nodeTracks(); // SH-EXTEND: what the node holds
    QCOMPARE(shown.size(), 2); // a song the catalogue does not hold is not shown
    QCOMPARE(shown.at(0).path, r.local);
    QCOMPARE(shown.at(1).path, uri);
    QCOMPARE(shown.at(1).tags.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("Song 3") });
    QVERIFY(shown.at(1).id < 0);
    // A mixed selection: any remote track turns the write commands off.
    QTRY_COMPARE(r.shell->model()->rowCount(), 2);
    r.shell->trackList()->selectTracks({ shown.at(0).id, shown.at(1).id });
    QTRY_COMPARE(r.offAmong(kWriteCommands), kWriteCommands);
}

void RemoteShellTest::aNotCheckedServerIsCheckedOnceBeforeItsSync()
{
    // RM-STATE: a server kept without a check is checked once, then synced; then it is checked.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    QCOMPARE(int(r.state()), int(remote::ServerEntry::State::NotChecked));
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requestsTo(s(u"ping")).size(), 1);
    QVERIFY(!fake.requestsTo(s(u"search3")).isEmpty());
    QCOMPARE(int(r.state()), int(remote::ServerEntry::State::Checked));
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requestsTo(s(u"ping")).size(), 1); // checked: not checked again
}

void RemoteShellTest::aRefusedServerIsAskedNothingMore()
{
    // RM-STATE: a key refused at the first check marks the server refused; then nothing is asked, by
    // this shell, by a later sync, or by a new window, until it is added again. Its node stays.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    fake.authError = 44;
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), qsizetype(1)); // the check, and no sync
    QCOMPARE(int(r.state()), int(remote::ServerEntry::State::Refused));
    QCOMPARE(r.remoteShell->lastMessage(), QStringLiteral("Navidrome (127.0.0.1): Navidrome refused the key."));
    QVERIFY(r.shell->navigator()->nodes().contains(QStringLiteral("remote:n1")));
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), qsizetype(1));
    r.remoteShell.reset();
    r.shell.reset();
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), qsizetype(1));
}

void RemoteShellTest::aHeldPassIsSaid()
{
    // RM-NODES: a sync that completed with its removals held says so (RM-SYNC round 4).
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    fake.reshape = [](const QString &e, QJsonObject *body) {
        if (e != QLatin1String("getScanStatus"))
            return;
        QJsonObject o = body->value(QStringLiteral("scanStatus")).toObject();
        o.insert(QStringLiteral("count"), 40); // more than the 30 it sends
        body->insert(QStringLiteral("scanStatus"), o);
    };
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(r.remoteShell->lastMessage(),
        QStringLiteral("Navidrome (127.0.0.1): 30 songs. Fewer songs were read than Navidrome counts, so nothing was removed."));
}

void RemoteShellTest::thePageShowsEachServersState()
{
    // RM-STATE: kept in the settings, read back, and shown on the Navidrome page.
    QTemporaryDir dir;
    QSettings settings(dir.filePath(QStringLiteral("s.ini")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    {
        remote::ServerList list(&settings, &keys);
        for (const char *a : { "http://127.0.0.1:1/a", "http://127.0.0.1:1/b", "http://127.0.0.1:1/c" })
            QCOMPARE(list.add(QUrl(QString::fromLatin1(a)), QStringLiteral("nds_Key0000000000000000000")), QString());
        QCOMPARE(list.setState(s(u"n2"), remote::ServerEntry::State::Checked), QString());
        QCOMPARE(list.setState(s(u"n3"), remote::ServerEntry::State::Refused), QString());
        QVERIFY(!list.setState(s(u"n9"), remote::ServerEntry::State::Checked).isEmpty());
    }
    remote::ServerList again(&settings, &keys);
    QCOMPARE(int(again.servers().value(0).state), int(remote::ServerEntry::State::NotChecked));
    QCOMPARE(int(again.servers().value(1).state), int(remote::ServerEntry::State::Checked));
    QCOMPARE(int(again.servers().value(2).state), int(remote::ServerEntry::State::Refused));
    NavidromePage page(&settings, &keys);
    page.load();
    auto *list = page.findChild<QListWidget *>(s(u"servers"));
    QVERIFY(list);
    QCOMPARE(list->count(), 3);
    QCOMPARE(list->item(0)->text(), s(u"http://127.0.0.1:1/a (not checked)"));
    QCOMPARE(list->item(1)->text(), s(u"http://127.0.0.1:1/b"));
    QCOMPARE(list->item(2)->text(), s(u"http://127.0.0.1:1/c (key refused)"));
    // A check with no answer leaves the server kept and not checked; one that answers checks it.
    FakeSubsonic slow;
    QVERIFY(slow.listen());
    slow.delayMs = 3000;
    page.setCheckTimeoutMs(300);
    page.findChild<QLineEdit *>(s(u"address"))->setText(slow.url().toString());
    page.findChild<QLineEdit *>(s(u"apiKey"))->setText(slow.key);
    page.findChild<QPushButton *>(s(u"add"))->click();
    QTRY_COMPARE_WITH_TIMEOUT(list->count(), 4, 10000);
    QCOMPARE(list->item(3)->text(), slow.url().toString() + s(u" (not checked)"));
    QCOMPARE(int(remote::ServerList(&settings, &keys).servers().value(3).state),
        int(remote::ServerEntry::State::NotChecked));
    // A check that answers marks the server checked, and the page shows its address alone.
    FakeSubsonic fine;
    QVERIFY(fine.listen());
    page.findChild<QLineEdit *>(s(u"address"))->setText(fine.url().toString());
    page.findChild<QLineEdit *>(s(u"apiKey"))->setText(fine.key);
    page.findChild<QPushButton *>(s(u"add"))->click();
    QTRY_COMPARE_WITH_TIMEOUT(list->count(), 5, 10000);
    QCOMPARE(list->item(4)->text(), fine.url().toString());
    QCOMPARE(int(remote::ServerList(&settings, &keys).servers().value(4).state),
        int(remote::ServerEntry::State::Checked));
}

void RemoteShellTest::theCommandsComeBackForALocalSelection()
{
    // RM-WINDOW: off for a remote selection, and on again, each that is implemented, for a local one.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    const QStringList all = kWriteCommands + QStringList { s(u"file.remove") }; // (N-5c) play is on throughout
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QTRY_COMPARE(r.offAmong(all), all);
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("library:Music")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 1);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QTRY_COMPARE(r.offAmong(all), QStringList());
}

void RemoteShellTest::eachCatalogueIsReadOncePerNode()
{
    // RM-WINDOW (D40), counted: choosing a remote node reads its catalogue once; selection changes read
    // nothing; Playing Tracks reads each server's catalogue at most once for the whole node.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    const int before = r.remoteShell->catalogueReads();
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    const int chosen = r.remoteShell->catalogueReads() - before;
    QVERIFY2(chosen >= 1 && chosen <= 1, qPrintable(QString::number(chosen)));
    const int afterChoosing = r.remoteShell->catalogueReads();
    for (int row = 0; row < 5; ++row)
        r.shell->trackList()->selectTracks({ r.shell->model()->trackId(row) });
    QTest::qWait(50);
    QCOMPARE(r.remoteShell->catalogueReads(), afterChoosing);
    QStringList queue;
    for (int i = 0; i < 10; ++i)
        queue.append(remote::songUri(QStringLiteral("n1"), QStringLiteral("s%1").arg(i)));
    r.shell->setPlayingPaths(queue);
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("playing")));
    QTRY_COMPARE(r.shell->nodeTracks().size(), 10);
    const int playing = r.remoteShell->catalogueReads() - afterChoosing;
    QVERIFY2(playing >= 1 && playing <= 2, qPrintable(QString::number(playing))); // not once per row
}

void RemoteShellTest::everyCommandButTheReadOnlyOnesIsOff()
{
    // RM-WINDOW (N4-LOCKS): the off-list is open. Every command of the catalogue is implemented here, most of
    // them only after a remote track is selected (as a package that implements one later would); with a
    // remote track selected, exactly the read-only ones are on. With a local track, every one is on.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    const QStringList all = r.actions.ids();
    QCOMPARE(all.size(), 80); // the catalogue N4-LOCKS was written against; a new entry must be ruled
    for (const QString &id : all)
        if (!r.actions.isImplemented(id))
            r.actions.implement(id, &r.standIns, [] { });
    QStringList readOnly = kReadOnlyCommands;
    readOnly.sort();
    QTRY_COMPARE(r.onAmong(all), readOnly);
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("library:Music")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 1);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QStringList everyOther;
    for (const QString &id : all)
        if (!kReadOnlyCommands.contains(id))
            everyOther.append(id);
    QTRY_COMPARE(r.offAmong(everyOther), QStringList());
}

void RemoteShellTest::theContextMenuOffersNothingForARemoteTrack()
{
    // RM-WINDOW: the track list's own context menu, every entry and submenu, for a remote track and for a
    // mixed selection in Playing Tracks (the N-4 review's probe): (N-5c) the play commands, and nothing else.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    auto *menu = r.window.findChild<QMenu *>(QStringLiteral("trackContextMenu"));
    QVERIFY(menu);
    QStringList on;
    std::function<void(QMenu *)> walk = [&](QMenu *m) {
        for (QAction *a : m->actions()) {
            if (a->isSeparator())
                continue;
            if (a->menu()) {
                walk(a->menu());
                continue;
            }
            if (a->isEnabled())
                on.append(a->objectName().isEmpty() ? QStringLiteral("(unnamed) ") + a->text() : a->objectName());
        }
    };
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QTest::qWait(50);
    walk(menu);
    QStringList play = kPlayCommands;
    play.sort();
    on.sort();
    QCOMPARE(on, play);
    on.clear();
    r.shell->setPlayingPaths({ r.local, remote::songUri(QStringLiteral("n1"), QStringLiteral("s3")) });
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("playing")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 2);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0), r.shell->model()->trackId(1) });
    QTest::qWait(50);
    walk(menu);
    on.sort();
    QCOMPARE(on, play);
}

void RemoteShellTest::viewRefreshAsksARefusedServerNothing()
{
    // RM-STATE: View > Refresh on a refused server's node asks nothing, and says why.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    fake.authError = 44;
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QCOMPARE(fake.requests.size(), qsizetype(1));
    for (int i = 0; i < 2; ++i) {
        QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
        QVERIFY(r.refreshWait());
    }
    QCOMPARE(fake.requests.size(), qsizetype(1));
    QCOMPARE(r.remoteShell->lastMessage(), QStringLiteral("Navidrome (127.0.0.1): Navidrome refused the key."));
}

void RemoteShellTest::theHeldLineIsSaidExactlyWhenHeld()
{
    // RM-NODES: the held line when, and only when, the sync held its removals (the N-4 review's six cases).
    struct Case {
        int songs;
        int count; // what getScanStatus says; -1: the fake's own
        const char *want; // H: the held line
    };
    const QString held = QStringLiteral(" Fewer songs were read than Navidrome counts, so nothing was removed.");
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    int count = -1;
    fake.reshape = [&count](const QString &e, QJsonObject *body) {
        if (e != QLatin1String("getScanStatus") || count < 0)
            return;
        QJsonObject o = body->value(QStringLiteral("scanStatus")).toObject();
        o.insert(QStringLiteral("count"), count);
        body->insert(QStringLiteral("scanStatus"), o);
    };
    r.addServer(fake);
    r.start();
    for (const Case &c : { Case { 30, -1, "30 songs." }, Case { 30, 40, "30 songs.H" }, Case { 20, -1, "20 songs." },
             Case { 20, 5, "20 songs." }, Case { 10, 15, "20 songs.H" }, Case { 10, -1, "10 songs." } }) {
        fake.fill(c.songs);
        count = c.count;
        QVERIFY(r.syncAndWait());
        QString want = QStringLiteral("Navidrome (127.0.0.1): ") + QString::fromLatin1(c.want);
        if (want.endsWith(u'H'))
            want = want.chopped(1) + held;
        QCOMPARE(r.remoteShell->lastMessage(), want);
    }
}

void RemoteShellTest::aLibraryChangeReadsNoCatalogue()
{
    // D40: a change in the local library, with a remote node on show, reads no catalogue again.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(30);
    r.addServer(fake);
    r.start();
    QVERIFY(r.syncAndWait());
    QVERIFY(r.shell->navigator()->selectNode(QStringLiteral("remote:n1")));
    QTRY_COMPARE(r.shell->model()->rowCount(), 30);
    const int before = r.remoteShell->catalogueReads();
    for (int i = 0; i < 3; ++i) {
        const QString extra = r.dir.path() + QStringLiteral("/music/x%1.flac").arg(i);
        QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), extra));
        QVERIFY(r.library->addFile(extra, QStringLiteral("Music"), r.now) != 0);
        QTest::qWait(30);
    }
    QTest::qWait(100);
    QCOMPARE(r.remoteShell->catalogueReads(), before);
    QCOMPARE(r.shell->model()->rowCount(), 30);
}

QTEST_MAIN(RemoteShellTest)
#include "tst_ui_remoteshell.moc"
