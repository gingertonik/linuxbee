// LOCKED ACCEPTANCE TEST (N-5c: the play commands for a remote selection, and how a remote song is shown).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-WINDOW and RM-SHOW, as N-5c words them). The rig is
// tst_ui_remoteshell's, with the real playback shell made before the stand-ins, so the play commands are its own.
#include <QAction>
#include <QJsonObject>
#include <QLabel>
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
#include "playback/remotesource.h"
#include "playerbar/playerbar.h"
#include "shell/libraryshell.h"
#include "shell/playbackshell.h"
#include "tags/tagreader.h"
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
};
// N-4 only: nothing can play a remote track until N-5.
const QStringList kPlayCommands { QStringLiteral("track.playNow"), QStringLiteral("track.queueNext"),
    QStringLiteral("track.queueLast") };

// A backend that writes down what it is told; whether it plays remote is the test's.
class Tape : public AudioBackend {
    Q_OBJECT
public:
    bool remote = true;
    QStringList log;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &path, double, quint64) override { log.append(QStringLiteral("next ") + path); }
    bool playsRemote() const override { return remote; }
};

// A catalogue that names one song, s1, with basic.flac's tags.
class OneSong : public RemoteSource {
public:
    ReadResult held;
    QString open(const QString &, QString *) override { return {}; }
    QString failure(const QString &) const override { return {}; }
    void release(const QString &) override { }
    void prefetch(const QString &) override { }
    ReadResult tags(const QString &path) const override
    {
        return path == remote::songUri(QStringLiteral("n1"), QStringLiteral("s1")) ? held : ReadResult { };
    }
};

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
    Tape tape;
    OneSong source;
    std::unique_ptr<PlaybackShell> play; // (N-5c) the real play commands, made before the stand-ins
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
        play = std::make_unique<PlaybackShell>(&window, &actions, library.get(), shell.get(), &tape, &settings, [this] { return now; });
        source.held = readTags(local);
        play->setRemoteSource(&source);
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

class RemotePlayCommandsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void playNowPlaysTheSelectedRemoteSongs();
    void queueNextAndLastTakeRemoteSongs();
    void theBarNamesARemoteSong();
    void aBackendThatDoesNotPlayRemoteStillRefuses();
};

namespace {

QStringList queued(const Rig &r)
{
    QStringList out;
    for (const PlayQueue::Entry &e : r.play->queue()->entries())
        out.append(e.path);
    return out;
}

QString uriOf(Rig &r, int row)
{
    return r.shell->shownPaths().value(row); // the rows in the order shown
}

QString barText(Rig &r)
{
    QLabel *label = r.play->bar()->findChild<QLabel *>(QStringLiteral("titleLabel"));
    return label ? label->text() : QStringLiteral("(no titleLabel)");
}

bool openRemote(Rig &r, FakeSubsonic &fake)
{
    if (!fake.listen())
        return false;
    fake.fill(30);
    r.addServer(fake);
    r.start();
    if (!r.syncAndWait() || !r.shell->navigator()->selectNode(QStringLiteral("remote:n1")))
        return false;
    for (int i = 0; i < 500 && r.shell->model()->rowCount() != 30; ++i)
        QTest::qWait(10);
    return r.shell->model()->rowCount() == 30;
}

}

void RemotePlayCommandsTest::playNowPlaysTheSelectedRemoteSongs()
{
    // RM-WINDOW (N-5c), PS-COMMANDS: Play Now with remote rows selected plays them, in the order shown.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(openRemote(r, fake));
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0), r.shell->model()->trackId(1) });
    QTRY_VERIFY(r.action(s(u"track.playNow"))->isEnabled());
    const QStringList chosen { uriOf(r, 0), uriOf(r, 1) };
    QVERIFY(remote::isRemote(chosen.at(0)) && remote::isRemote(chosen.at(1)));
    r.action(s(u"track.playNow"))->trigger();
    QTRY_COMPARE(queued(r), chosen);
    QTRY_VERIFY2(r.tape.log.contains(QStringLiteral("load ") + chosen.at(0)), qPrintable(r.tape.log.join(u'|')));
}

void RemotePlayCommandsTest::queueNextAndLastTakeRemoteSongs()
{
    // RM-WINDOW (N-5c), Q-EDIT: Queue Next puts a remote song after the playing one, Queue Last at the end.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(openRemote(r, fake));
    r.play->queue()->playNow({ r.local }, 0);
    QTRY_COMPARE(r.play->queue()->currentPath(), r.local);
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(2) });
    QTRY_VERIFY(r.action(s(u"track.queueLast"))->isEnabled());
    r.action(s(u"track.queueLast"))->trigger();
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(3) });
    QTRY_VERIFY(r.action(s(u"track.queueNext"))->isEnabled());
    r.action(s(u"track.queueNext"))->trigger();
    QTRY_COMPARE(queued(r), (QStringList { r.local, uriOf(r, 3), uriOf(r, 2) }));
}

void RemotePlayCommandsTest::theBarNamesARemoteSong()
{
    // PB-TITLE, PS-TITLE (N-5c): the bar shows a remote song as its catalogue names it, "Artist - Title";
    // one the catalogue does not name is "Navidrome song", never its id.
    Rig r;
    FakeSubsonic fake;
    QVERIFY(openRemote(r, fake));
    const QString title = r.source.held.tags.first(QStringLiteral("Title"));
    const QString artist = r.source.held.tags.joined(QStringLiteral("Artist"));
    QVERIFY(!title.isEmpty() && !artist.isEmpty());
    r.play->queue()->playNow({ remote::songUri(s(u"n1"), s(u"s1")) }, 0);
    QTRY_COMPARE(barText(r), artist + s(u" - ") + title);
    const QString unnamed = remote::songUri(s(u"n1"), s(u"zq9.flac"));
    r.play->queue()->playNow({ unnamed }, 0);
    QTRY_COMPARE(r.play->queue()->currentPath(), unnamed);
    QTRY_COMPARE(barText(r), s(u"Navidrome song"));
}

void RemotePlayCommandsTest::aBackendThatDoesNotPlayRemoteStillRefuses()
{
    // RM-READ (N4-LOCKS), RM-WINDOW (N-5c): the play commands are on for a remote selection whatever the
    // backend; one that does not play remote is never given a remote path, and the player says why.
    Rig r;
    r.tape.remote = false;
    FakeSubsonic fake;
    QVERIFY(openRemote(r, fake));
    r.shell->trackList()->selectTracks({ r.shell->model()->trackId(0) });
    QTRY_VERIFY(r.action(s(u"track.playNow"))->isEnabled());
    QSignalSpy errors(r.play->player(), &Player::playbackError);
    r.action(s(u"track.playNow"))->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(errors.count() >= 1, 5000);
    QCOMPARE(errors.first().at(1).toString(), s(u"Navidrome songs cannot be played yet."));
    for (const QString &line : std::as_const(r.tape.log))
        QVERIFY2(!line.contains(s(u"navidrome:")), qPrintable(line));
}

QTEST_MAIN(RemotePlayCommandsTest)
#include "tst_ui_remote_play_commands.moc"
