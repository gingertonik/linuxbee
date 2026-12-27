#include <QApplication>
#include <QDBusConnection>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QMessageBox>
#include <QPixmap>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextStream>
#include <QTimer>

#include <memory>

#include "actions/actionregistry.h"
#include "app/appinfo.h"
#include "app/profile.h"
#include "app/quitonsignal.h"
#include "desktop/mprisservice.h"
#include "library/library.h"
#include "library/startleftovers.h"
#include "mainwindow/mainwindow.h"
#include "playlists/autoplayliststore.h"
#include "playlists/playliststore.h"
#include "audio/devicebackend.h"
#include "playback/threadedbackend.h"
#include "remote/plays.h"
#include "remote/reach.h"
#include "remote/relay.h"
#include "remote/relaysource.h"
#include "remote/remote.h"
#include "remote/servers.h"
#include "shell/albumviewing.h"
#include "shell/artistbrowsing.h"
#include "shell/autoplaylistnodes.h"
#include "shell/backgroundshell.h"
#include "shell/details.h"
#include "shell/librarypreferences.h"
#include "shell/libraryshell.h"
#include "shell/playbackshell.h"
#include "shell/playlistediting.h"
#include "shell/remoteshell.h"
#include "shell/scanprogress.h"
#include "shell/navidromepreferences.h"
#include "shell/tagspreferences.h"
#include "shell/toolsshell.h"
#include "skins/skinapplier.h"
#include "skins/skinchoosing.h"

// W-MAIN (docs/spec/main-window.md): the settings file linuxbee.ini in the
// user's configuration folder, an ActionRegistry loaded from it, a MainWindow,
// and on exit the hotkeys saved. --version prints and leaves no trace;
// --screenshot FILE pictures the window for a person (and the gate) to judge.
// --commands (TS-MAIN) prints the id of every implemented command and leaves.
// AB-MAIN (docs/spec/artist-browser.md): --parts prints whether the artist browser
// is shown, after everything is built, and leaves.
// W-MAIN "Options": the whole command line is read before anything is done,
// and a mistake ends the program with a usage message and status 2.
// SH-MAIN (docs/spec/library-shell.md): the library (library.db in the data
// folder, playlists beside it) is opened, the shell is built over the window,
// the file choosers and the clock come in through the hooks, and saveState,
// the hotkeys and sync() go on the way out. A library that cannot be opened
// ends with a line on standard error containing `library cannot be opened`,
// the same in a message box (unless --screenshot), and status 4; the file is
// not touched and no window is shown.
int main(int argc, char *argv[])
{
    const QString usage = QStringLiteral("usage: linuxbee [--version] [--commands] [--services] "
                                         "[--pages] [--parts] [--screenshot FILE] [FILE...]");
    bool wantVersion = false;
    bool wantCommands = false;
    bool wantServices = false;
    bool wantPages = false;
    bool wantParts = false;
    QString shotFile;
    bool wantShot = false;
    for (int i = 1; i < argc; ++i) {
        const QString word = QString::fromLocal8Bit(argv[i]);
        if (word == QStringLiteral("--version")) {
            wantVersion = true;
        } else if (word == QStringLiteral("--commands")) {
            wantCommands = true;
        } else if (word == QStringLiteral("--services")) {
            wantServices = true;
        } else if (word == QStringLiteral("--pages")) {
            wantPages = true;
        } else if (word == QStringLiteral("--parts")) {
            wantParts = true;
        } else if (word == QStringLiteral("--screenshot")) {
            // A mistake: given twice, the last word, or followed by an option.
            QString problem;
            if (wantShot)
                problem = QStringLiteral("--screenshot given twice");
            else if (i + 1 >= argc)
                problem = QStringLiteral("--screenshot needs a file");
            else if (QString::fromLocal8Bit(argv[i + 1]).startsWith(QStringLiteral("--")))
                problem = QStringLiteral("--screenshot needs a file, not an option");
            if (!problem.isEmpty()) {
                QTextStream(stderr) << QStringLiteral("linuxbee: ") + problem << '\n'
                                    << usage << '\n';
                return 2;
            }
            shotFile = QString::fromLocal8Bit(argv[++i]); // the next word is the file
            wantShot = true;
        } else if (word.startsWith(QStringLiteral("--"))) {
            QTextStream(stderr) << QStringLiteral("linuxbee: unknown option ") + word << '\n'
                                << usage << '\n';
            return 2;
        }
        // Any other word is a file handed over by the desktop: accepted, and for now ignored.
    }
    if (wantVersion) {
        // Print the version line and exit without opening a window or writing a file.
        QTextStream(stdout) << linuxbee::ui::versionLine() << '\n';
        return 0;
    }

    QApplication application(argc, argv);
    linuxbee::ui::applyApplicationInfo(application);

    // W-ONE: one program a profile. The lock comes first, before anything is opened or
    // written, and is let go when main ends; W-ADOPT: under it, an older build's files
    // are taken along before the library is opened.
    const QString dataDir = linuxbee::ui::profileDataFolder();
    const QString configDir = linuxbee::ui::profileSettingsFolder();
    linuxbee::ui::ProfileLock profileLock(dataDir);
    if (profileLock.state() != linuxbee::ui::ProfileLock::State::Held) {
        QTextStream(stderr) << profileLock.message() << '\n';
        return profileLock.state() == linuxbee::ui::ProfileLock::State::Busy ? 5 : 4;
    }
    // An older build that is still running does not know the lock: nothing is moved under it.
    for (const QString &folder : { configDir, dataDir }) {
        const QString busy = linuxbee::ui::olderFilesInUse(folder);
        if (!busy.isEmpty()) {
            QTextStream(stderr) << busy << '\n';
            return 5;
        }
    }
    for (const QString &line :
        linuxbee::ui::adoptOlderFiles(configDir) + linuxbee::ui::adoptOlderFiles(dataDir))
        QTextStream(stderr) << line << '\n';
    // Never an empty library while an older one waits.
    const QString notTaken = linuxbee::ui::libraryNotTakenOver(dataDir);
    if (!notTaken.isEmpty()) {
        QTextStream(stderr) << notTaken << '\n';
        if (!wantShot) // a screenshot run has no person to answer a dialog
            QMessageBox::critical(nullptr, linuxbee::ui::applicationDisplayName(), notTaken);
        return 6;
    }

    const QString iniPath = configDir + QStringLiteral("/linuxbee.ini");
    QDir().mkpath(configDir);
    QSettings settings(iniPath, QSettings::IniFormat);

    // SH-MAIN: library.db in the data folder, the playlists in the folder
    // `playlists` beside it; missing folders are created.
    const QString dbPath = dataDir + QStringLiteral("/library.db");
    QString libraryError;
    auto library = linuxbee::Library::open(dbPath, &libraryError);
    if (!library) {
        const QString reason
            = QCoreApplication::translate("main", "linuxbee: library cannot be opened: %1")
                  .arg(libraryError);
        QTextStream(stderr) << reason << '\n';
        if (!wantShot) // a screenshot run has no person to answer a dialog
            QMessageBox::critical(nullptr, linuxbee::ui::applicationDisplayName(), reason);
        return 4; // the file is not touched and no window is shown
    }
    // L-SCHEMA: a library of an older schema was copied before it was brought up to date; the
    // one line goes to standard error here and to the status bar once the window is made.
    const QString stepNotice = linuxbee::schemaStepNotice(library->stepAtOpening());
    if (!stepNotice.isEmpty())
        QTextStream(stderr) << QStringLiteral("linuxbee: ") << stepNotice << '\n';
    QDir().mkpath(dataDir + QStringLiteral("/playlists"));
    linuxbee::PlaylistStore playlists(dataDir + QStringLiteral("/playlists"));
    // L-OPEN-LEFTOVERS, Y-LEFTOVERS: the half-made files a kill left are said, after the schema
    // line, to standard error; the three counts (removed, not checked, not removed) go to the
    // status bar.
    const linuxbee::StartLeftovers left = linuxbee::sweepAtStart(*library, playlists);
    {
        QTextStream err(stderr);
        for (const QString &line : linuxbee::startLeftoverLines(left, QStringLiteral("linuxbee")))
            err << line << '\n';
    }

    linuxbee::ui::ActionRegistry registry;
    registry.load(settings);

    // SK-MAIN (docs/spec/skins.md): the stored skin is applied to the application at once, made
    // before the window, so the window is drawn in it.
    linuxbee::ui::SkinApplier skinApplier(&application, &settings);

    linuxbee::ui::MainWindow window(&registry, &settings);
    // L-OPEN-LEFTOVERS, L-SCHEMA: the count first, no path; the whole notice, with the copy's
    // place, is the bar's tooltip when a step ran.
    const QString startLine = linuxbee::startLine(library->stepAtOpening(), left);
    window.showStartLine(startLine, linuxbee::ui::startDetails(stepNotice, left));

    // SC-MAIN (docs/spec/skins.md): View > Skins, over the window, the registry and the applier,
    // with the folder `skins` in the data folder (made when a skin is added, not here).
    linuxbee::ui::SkinChoosing skinChoosing(&window, &registry, &skinApplier,
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/skins"));

    // SH-MAIN: the choosers start in the user's music folder; `now` is UTC.
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    linuxbee::ui::ShellHooks hooks;
    hooks.chooseFolders = [startDir] {
        // One folder, as a list: the shell scans every folder it is given,
        // and an empty answer means the user cancelled (SH-COMMANDS).
        const QString folder = QFileDialog::getExistingDirectory(
            nullptr, QCoreApplication::translate("main", "Choose folders to scan"), startDir);
        return folder.isEmpty() ? QStringList() : QStringList({ folder });
    };
    hooks.chooseFiles = [startDir] {
        return QFileDialog::getOpenFileNames(
            nullptr, QCoreApplication::translate("main", "Choose files to add"), startDir);
    };
    hooks.now = [] { return QDateTime::currentDateTimeUtc(); };

    // The shell is handed the window, the registry, the library, the
    // playlists, the settings and the hooks; it is destroyed before the
    // window, whose panels it fills.
    linuxbee::ui::LibraryShell shell(
        &window, &registry, library.get(), &playlists, &settings, hooks);

    // AN-MAIN: the auto-playlists in the folder `auto-playlists` beside `playlists`, listed in the
    // navigator and shown by the shell with the default hooks; declared after the shell, so they
    // go before it.
    linuxbee::AutoPlaylistStore autoPlaylists(dataDir + QStringLiteral("/auto-playlists"));
    linuxbee::ui::AutoPlaylistNodes autoPlaylistNodes(
        &window, &shell, library.get(), &autoPlaylists);

    // AB-MAIN: the artist browser beside the track list, over the library shell;
    // it is destroyed before the shell.
    linuxbee::ui::ArtistBrowsing artistBrowsing(&shell, &settings);

    // AV-MAIN (docs/spec/album-view.md): the Album and Tracks view in the library page, over the
    // library shell and the settings; declared after the shell, so it is destroyed before it.
    linuxbee::ui::AlbumViewing albumViewing(&shell, &settings);

    // PE-MAIN: the playlist commands of the navigator's right click and File > Playlists > New
    // Playlist, with the window's own dialogs; declared after the shell, it goes before the shell.
    // PE-DUPLICATES: the warning follows the setting playlists/warnOnDuplicates, read at each add
    // by the Library page's rule: false only for false or 0 in any case of letters, true when
    // missing.
    linuxbee::ui::PlaylistEditing::Hooks playlistHooks;
    playlistHooks.warnOnDuplicates = [&settings] {
        const QString text
            = settings.value(QStringLiteral("playlists/warnOnDuplicates")).toString().toLower();
        return !(text == QStringLiteral("false") || text == QStringLiteral("0"));
    };
    linuxbee::ui::PlaylistEditing playlistEditing(
        &window, &registry, &shell, &playlists, playlistHooks);

    // TS-MAIN: the tools shell, with the default presenter (the dialogs run modally).
    linuxbee::ui::ToolsShell tools(&window, &registry, library.get(), &shell, &settings);

    // PS-MAIN: the real sound. The backend keeps the sound on a thread of its own, and makes
    // what plays there (makeDeviceBackend). The playback shell is over the backend. On the way
    // out the playback shell goes first, while the backend still exists.
    //
    // RM-PLAY (N-5b): a remote song plays through one relay (listening, on 127.0.0.1) and one
    // source over it and the catalogues. Both are made before the backend, so they outlive it and
    // every tag read it starts, the next file's on its detached thread included (RemoteSource's
    // lifetime), and go after it. The source's servers are set below, on this thread, once the key
    // store exists; until then no server can be reached.
    linuxbee::remote::Relay relay;
    QString relayError;
    if (!relay.listen(&relayError))
        QTextStream(stderr) << QStringLiteral("linuxbee: Navidrome songs cannot be played: ")
                            << relayError << '\n';
    linuxbee::remote::RelaySource remoteSource(&relay,
        [dataDir](const QString &serverKey,
            const QString &songId) -> std::optional<linuxbee::LibraryTrack> {
            // The catalogue of RemoteShell: <data>/remote/<key>/remote.db, read on a connection of
            // this call's own, from whichever thread asks. A key that names no folder of its own
            // reads nothing.
            if (serverKey == QStringLiteral(".") || serverKey == QStringLiteral(".."))
                return std::nullopt;
            return linuxbee::remote::readCatalogueTrack(
                dataDir + QStringLiteral("/remote/") + serverKey + QStringLiteral("/remote.db"),
                serverKey, songId);
        });
    linuxbee::ThreadedAudioBackend backend(
        [&remoteSource] { return linuxbee::ui::makeDeviceBackendWith(&remoteSource); });
    auto playback = std::make_unique<linuxbee::ui::PlaybackShell>(
        &window, &registry, library.get(), &shell, &backend, &settings, hooks.now);
    // PS-TITLE, PS-ERROR (N-5b round 2): a remote song is named from the source's catalogue.
    playback->setRemoteSource(&remoteSource);

    // SP-MAIN (docs/spec/scan-runner.md): the scan's row in the status bar and File > Stop Scan,
    // with the default question; declared after the shell whose runner it watches, so it goes
    // before it.
    linuxbee::ui::ScanProgress scanProgress(&window, &registry);
    scanProgress.watch(shell.scanner());

    if (wantCommands) {
        // TS-MAIN: every command that has its behaviour, in catalogue order, with no window.
        QTextStream out(stdout);
        for (const QString &id : registry.ids()) {
            if (registry.isImplemented(id))
                out << id << '\n';
        }
        out.flush();
        return 0;
    }
    // BG-MAIN: the background shell on the session bus. Closing it from the desktop
    // closes the window. Its clock is the one the other shells use. It is made after the
    // --commands answer, so --commands never touches the bus.
    linuxbee::ui::BackgroundShell::Hooks backgroundHooks;
    backgroundHooks.now = hooks.now;
    backgroundHooks.quit = [&window] { window.close(); };
    auto background = std::make_unique<linuxbee::ui::BackgroundShell>(&window, library.get(),
        playback.get(), &settings, backgroundHooks, QDBusConnection::sessionBus());
    scanProgress.watch(background->scanner()); // SP-MAIN: the folder monitor's scans too

    // LP-MAIN: the Library page joins the preferences, with the default folder chooser.
    // SH-SEARCH: applying the page makes the box take effect at once, with the dialog open.
    linuxbee::ui::installLibraryPreferences(
        &tools, background.get(), &settings, { }, [&shell] { shell.readSearchSettings(); });
    // W-ID3V1-PREF: the Tags page follows the Library page; the tools shell's saves read the
    // setting.
    linuxbee::ui::installTagsPreferences(&tools, &settings);
    // RM-PAGE: the Navidrome page is the last of the pages, its keys in the system keyring.
    linuxbee::remote::KeyStore *remoteKeys
        = linuxbee::ui::installNavidromePreferences(&tools, &settings);

    if (wantServices) {
        // BG-MAIN: what the shell found, with no window: whether the media keys are on,
        // and how many folders are monitored. The program ends with status 0.
        QTextStream out(stdout);
        out << (background->mpris()->isRunning() ? QStringLiteral("mpris=on")
                                                 : QStringLiteral("mpris=off"))
            << '\n';
        out << QStringLiteral("monitored=%1").arg(background->monitoredFolders().size()) << '\n';
        out.flush();
        return 0;
    }
    if (wantPages) {
        // LP-MAIN: the title of every preferences page, in order, with no window.
        QTextStream out(stdout);
        for (const QString &title : tools.preferencesPages())
            out << title << '\n';
        out.flush();
        return 0;
    }
    if (wantParts) {
        // AB-MAIN: whether the artist browser is on show, with no window. Later plans add lines of
        // their own.
        QTextStream out(stdout);
        out << (artistBrowsing.isShown() ? QStringLiteral("artist-browser=shown")
                                         : QStringLiteral("artist-browser=hidden"))
            << '\n';
        // AN-MAIN: how many auto-playlists the store holds.
        out << QStringLiteral("auto-playlists=%1").arg(autoPlaylists.names().size()) << '\n';
        // AV-MAIN: which view the library page starts on, albums or tracks.
        out << QStringLiteral("main-view=%1").arg(albumViewing.mode()) << '\n';
        // SK-MAIN: the skin by the name of its file, or none when there is no skin.
        const QString skinFile = skinApplier.currentFile();
        out << (skinFile.isEmpty() ? QStringLiteral("skin=none")
                                   : QStringLiteral("skin=%1").arg(QFileInfo(skinFile).fileName()))
            << '\n';
        out.flush();
        return 0;
    }
    // RM-NODES: the Navidrome servers in the window, over the page's key store and this profile's
    // data folder; made last, so every command that has its behaviour is there to be turned off
    // for remote tracks, and none of it exists in the starts above that print and exit. The
    // catalogues show at once; the servers are synced behind them. Declared after the shell and
    // the tools shell, so it goes before them.
    // RM-REACH (N-9d): the servers that did not answer, tried once a minute. Made before the
    // shell and the plays, so it outlives what is connected to it.
    linuxbee::remote::Reach reach;
    linuxbee::ui::RemoteShell remoteShell(&shell, &settings, remoteKeys, dataDir);
    remoteShell.setReach(&reach);
    // RM-PLAY: the source's servers and their keys, read here, on the window's thread, where the
    // settings and the key store live (never from the audio thread), as one snapshot: now that the
    // key store exists, after each sync, and (N-5b round 2) after every add and remove the list
    // makes, so that a server taken out in Preferences is asked nothing more from that moment.
    // RM-PLAYS (N-6): what is heard of a Navidrome song goes to its server: now-playing, and each
    // counted play through the queue of <data>/remote/<key>/remote.db, on the real clock (UTC). It
    // is given the same snapshot as the source, and sends what is waiting at start, after each sync
    // and after each change of the list (giveServers). A play kept because its song is gone is said
    // in the status bar. Declared after the playback shell, so it goes before it.
    linuxbee::remote::Plays plays(
        dataDir + QStringLiteral("/remote"), [] { return QDateTime::currentDateTimeUtc(); });
    plays.watch(playback->player());
    // RM-REACH: what each request of the plays heard; the plays that wait go when a server is back.
    QObject::connect(&plays, &linuxbee::remote::Plays::heard, &reach,
        [&reach](const QString &key, bool answered, bool keyRefused) {
            if (answered)
                reach.answered(key, keyRefused);
            else
                reach.noAnswer(key);
        });
    QObject::connect(
        &reach, &linuxbee::remote::Reach::back, &plays, [&plays] { plays.sendWaiting(); });
    // RM-REFUSED (N-7c round 2): one line for what only memory has, what the server did not take
    // and the plays whose song is gone, over all servers, what may be lost first. It goes when all
    // are 0, if the bar still shows it.
    struct Waiting {
        QHash<QString, int> notWritten, notTaken, notSent; // by server key
        QString said;
    };
    auto counts = std::make_shared<Waiting>();
    auto sayWaiting = [&window, counts] {
        const auto total = [](const QHash<QString, int> &each) {
            int sum = 0;
            for (const int one : each)
                sum += one;
            return sum;
        };
        const QString words = linuxbee::remote::Plays::statusWords(
            total(counts->notWritten), total(counts->notTaken), total(counts->notSent));
        if (!words.isEmpty())
            window.statusBar()->showMessage(words);
        else if (!counts->said.isEmpty() && window.statusBar()->currentMessage() == counts->said)
            window.statusBar()->clearMessage();
        counts->said = words;
    };
    QObject::connect(&plays, &linuxbee::remote::Plays::notWritten, &remoteShell,
        [counts, sayWaiting](const QString &key, int count) {
            counts->notWritten.insert(key, count);
            sayWaiting();
        });
    QObject::connect(&plays, &linuxbee::remote::Plays::notTaken, &remoteShell,
        [counts, sayWaiting](const QString &key, int count) {
            counts->notTaken.insert(key, count);
            sayWaiting();
        });
    QObject::connect(&plays, &linuxbee::remote::Plays::notSent, &remoteShell,
        [counts, sayWaiting](const QString &key, int count) {
            counts->notSent.insert(key, count);
            sayWaiting();
        });
    auto giveServers = [&settings, remoteKeys, &remoteSource, &plays, &reach] {
        const linuxbee::remote::ServerList list(&settings, remoteKeys);
        QList<linuxbee::remote::Server> servers;
        // RM-REACH: a server marked as refusing its key is never tried.
        QList<linuxbee::remote::Server> tried;
        for (const linuxbee::remote::ServerEntry &entry : list.servers()) {
            QString error;
            if (const auto server = list.server(entry.key, &error)) {
                servers.append(*server);
                if (entry.state != linuxbee::remote::ServerEntry::State::Refused)
                    tried.append(*server);
            }
        }
        reach.setServers(tried);
        remoteSource.setServers(servers);
        plays.setServers(servers);
        plays.sendWaiting();
    };
    giveServers();
    QObject::connect(&remoteShell, &linuxbee::ui::RemoteShell::synced, &remoteShell,
        [giveServers, &plays](const QString &key, bool completed) {
            giveServers();
            if (completed) // RM-PLAYS (round 2): its queue is sent nothing before this
                plays.catalogueSynced(key);
        });
    QObject::connect(linuxbee::remote::serverListChanges(),
        &linuxbee::remote::ServerListChanges::changed, &remoteShell,
        [giveServers] { giveServers(); });
    remoteShell.syncAll();
    window.show();

    QObject::connect(&application, &QApplication::aboutToQuit, [&] {
        // W-MAIN: on exit the hotkeys are saved, and the layout with them
        // (closing the window already saved it; a quit that skipped closing
        // must not lose it). SH-MAIN: the shell's state goes first, then the
        // hotkeys, then sync(). PS-MAIN: the playback shell's state goes
        // before all of it, and the playback shell is destroyed (stopping the sound).
        // BG-MAIN: the background shell goes first, so the bus is left before anything is saved.
        background.reset();
        playback->saveState();
        playback.reset();
        window.saveLayout();
        shell.saveState();
        registry.save(settings);
        settings.sync();
    });

    if (wantShot) {
        // Give the event loop a moment so the window is laid out and drawn, then
        // save the picture and exit: 0 when it was saved, 3 when it could not be.
        QTimer::singleShot(300, [&window, shotFile, &application] {
            const QPixmap pm = window.grab();
            const bool saved = pm.save(shotFile, "PNG");
            application.exit(saved ? 0 : 3);
        });
    }

    linuxbee::ui::quitOnSignals(&application); // W-SIGNAL
    return application.exec();
}
