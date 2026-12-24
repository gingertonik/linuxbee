#include "shell/playbackshell.h"

#include <QAction>
#include <QFileInfo>
#include <QSettings>
#include <QStatusBar>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "playback/remotesource.h"
#include "playerbar/playerbar.h"
#include "remote/remote.h"
#include "shell/libraryshell.h"
#include "shell/pendingplays.h"
#include "sound/replaygain.h"

namespace linuxbee::ui {

namespace {

// PS-TITLE: "Artist - Title", every artist joined as the tag reader joins them; the title alone
// without an artist; empty without a title.
QString nameOf(const TrackTags &tags)
{
    const QString title = tags.first(QStringLiteral("Title"));
    if (title.isEmpty())
        return { };
    const QString artist = tags.joined(QStringLiteral("Artist"));
    return artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
}

}

struct PlaybackShell::Private {
    Library *library = nullptr;
    LibraryShell *libraryShell = nullptr;
    MainWindow *window = nullptr;
    ActionRegistry *actions = nullptr;
    QSettings *settings = nullptr;
    std::function<QDateTime()> now;
    PlayQueue *queue = nullptr;
    Player *player = nullptr;
    AudioBackend *backend = nullptr; // asked at each play request whether it plays remote (RM-PLAY)
    RemoteSource *remoteSource = nullptr; // not owned: names a remote song from its catalogue
    PlayerBar *bar = nullptr;
    PendingPlays *pending = nullptr;
    QString lastMessage;
    GainOptions::Mode gainMode = GainOptions::Mode::Off;
    // PS-GAIN speed: the factors last worked out, by path (the player asks for the playing track's
    // and the next track's; a few at most).
    QHash<QString, double> kept;

    // PS-GAIN: the factor for a path under the mode; the library is asked once per path and mode.
    double factorFor(const QString &path)
    {
        const auto found = kept.constFind(path);
        if (found != kept.constEnd())
            return found.value();
        double factor = 1.0;
        const auto look = library->readTrackByPath(path);
        if (look.failed())
            return 1.0; // L-READFAIL 3: unity, and not kept, so the next play looks again
        if (const auto &track = look.value()) {
            GainOptions options;
            options.mode = gainMode;
            factor = gainFactor(gainFromTags(track->tags), options);
        }
        if (kept.size() >= 4)
            kept.clear();
        kept.insert(path, factor);
        return factor;
    }

    // PS-COUNT: the status bar and lastMessage() say the same line.
    void say(const QString &message)
    {
        lastMessage = message;
        window->statusBar()->showMessage(message);
    }

    // PS-GAIN: the one checked command is the mode; the player is given the function again.
    void showGainMode()
    {
        const struct {
            const char16_t *id;
            GainOptions::Mode mode;
        } modes[] = {
            { u"controls.gain.off", GainOptions::Mode::Off },
            { u"controls.gain.track", GainOptions::Mode::Track },
            { u"controls.gain.album", GainOptions::Mode::Album },
        };
        for (const auto &entry : modes) {
            if (QAction *action = actions->action(QString::fromUtf16(entry.id)))
                action->setChecked(entry.mode == gainMode);
        }
    }

    // PS-GAIN: a new mode drops the kept answer and the player is given the function again.
    void applyGainMode()
    {
        kept.clear();
        player->setTrackVolume([this](const QString &path) { return factorFor(path); });
    }
};

PlaybackShell::PlaybackShell(MainWindow *window, ActionRegistry *actions, Library *library,
    LibraryShell *libraryShell, AudioBackend *backend, QSettings *settings,
    std::function<QDateTime()> now, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->window = window;
    d->actions = actions;
    d->library = library;
    d->libraryShell = libraryShell;
    d->settings = settings;
    d->backend = backend;
    d->now = std::move(now);

    // PS-BUILD: the queue and the player are children of the shell; the bar
    // has no parent, the window owns it once it is in the panel.
    d->queue = new PlayQueue(this);
    d->player = new Player(d->queue, backend, this);
    d->bar = new PlayerBar(d->player, d->queue, actions);
    window->setPanelWidget(MainWindow::Panel::PlayerBar, d->bar);
    d->bar->restoreState(*settings); // PB-STORE, at once

    // PS-GAIN: the stored mode, or Off for no value or any other.
    const QString storedGain = settings->value(QStringLiteral("playback/gain")).toString();
    if (storedGain == QStringLiteral("track"))
        d->gainMode = GainOptions::Mode::Track;
    else if (storedGain == QStringLiteral("album"))
        d->gainMode = GainOptions::Mode::Album;
    const struct {
        const char16_t *id;
        GainOptions::Mode mode;
        const char *text;
    } gainCommands[] = {
        { u"controls.gain.off", GainOptions::Mode::Off, "off" },
        { u"controls.gain.track", GainOptions::Mode::Track, "track" },
        { u"controls.gain.album", GainOptions::Mode::Album, "album" },
    };
    for (const auto &command : gainCommands) {
        const GainOptions::Mode mode = command.mode;
        const QString text = QString::fromLatin1(command.text);
        actions->implement(QString::fromUtf16(command.id), this, [this, mode, text] {
            // Choosing the mode that is on changes nothing but its tick, which the click toggled.
            if (mode != d->gainMode) {
                d->gainMode = mode;
                d->settings->setValue(QStringLiteral("playback/gain"), text);
                d->applyGainMode();
            }
            d->showGainMode();
        });
    }
    d->showGainMode();
    d->applyGainMode();
    // PS-GAIN: what the library holds for a track changed; the kept answer goes.
    connect(library, &Library::tracksUpdated, this, [this] { d->kept.clear(); });

    // PS-MOVED: a file the library says moved is renamed in the queue and in the player,
    // which goes on playing it.
    connect(library, &Library::pathsMoved, this,
        [this](const QHash<QString, QString> &oldToNew) { d->player->renamePaths(oldToNew); });

    // PS-PLAY: the library shell asks for a list played from a row.
    connect(libraryShell, &LibraryShell::playRequested, this,
        [this](const QStringList &paths, int index) {
            // PS-REMOTE (N-5b): with a backend that plays remote, the list is played as given,
            // remote rows and local, from the chosen row. Asked now, not at construction: the
            // window's backend is made on its own thread and answers false until it is.
            if (d->backend->playsRemote()) {
                d->queue->playNow(paths, index);
                return;
            }
            // PS-REMOTE (until N-5): nothing is played from a remote row. From a local row the
            // queue takes the list's local rows only; the chosen row's place is counted among them.
            QStringList local;
            int chosen = -1;
            for (int i = 0; i < paths.size(); ++i) {
                if (remote::claimsRemote(paths.at(i))) {
                    if (i == index) {
                        const QString message
                            = QStringLiteral("Navidrome songs cannot be played yet.");
                        d->lastMessage = message;
                        d->window->statusBar()->showMessage(message);
                        return;
                    }
                    continue;
                }
                if (i == index)
                    chosen = int(local.size());
                local.append(paths.at(i));
            }
            d->queue->playNow(local, chosen < 0 ? index : chosen);
        });

    // PS-TRASHED: files that went to the trash leave the queue, but the one playing. The
    // player is told nothing.
    connect(libraryShell, &LibraryShell::filesTrashed, this,
        [this](const QStringList &paths) { d->queue->removePaths(paths); });

    // PS-UNQUEUE: the Delete key in Playing Tracks takes the tracks out of the queue, but the
    // playing one, in one change. The player is told nothing.
    connect(
        libraryShell, &LibraryShell::queueRemovalRequested, this, [this](const QStringList &paths) {
            // Found before the removal: removePaths leaves the current entry where it is.
            const QList<PlayQueue::Entry> before = d->queue->entries();
            const int at = d->queue->currentIndex();
            const bool currentNamed
                = at >= 0 && at < before.size() && paths.contains(before.at(at).path);
            const int n = d->queue->removePaths(paths);
            QString message;
            if (n > 0 && !currentNamed)
                message = QStringLiteral("Removed %1 from the queue").arg(n);
            else if (n > 0)
                message
                    = QStringLiteral("Removed %1 from the queue; the playing track stays").arg(n);
            else if (currentNamed)
                message = QStringLiteral("The playing track stays in the queue");
            else
                return;
            d->lastMessage = message;
            d->window->statusBar()->showMessage(message);
        });

    // PS-NODE: a playlist the navigator reports activated is chosen first if it is
    // not on show, then played whole, from its first track, in its own order. An
    // auto-playlist is chosen the same way, and the queue plays the tracks the list
    // shows, in the order shown, from the first. Any other node, or a playlist with
    // no track the library knows, or an auto-playlist that shows nothing, plays
    // nothing.
    connect(d->libraryShell->navigator(), &NavigatorPanel::nodeActivated, this,
        [this](const QString &nodeId) {
            const QString automatic = QStringLiteral("auto:");
            const QString prefix = QStringLiteral("playlist:");
            const bool isAuto = nodeId.startsWith(automatic) && nodeId.size() > automatic.size();
            if (!isAuto && (!nodeId.startsWith(prefix) || nodeId.size() <= prefix.size()))
                return;
            NavigatorPanel *navigator = d->libraryShell->navigator();
            if (navigator->currentNode() != nodeId && !navigator->selectNode(nodeId))
                return;
            QStringList paths;
            if (isAuto) {
                // An auto-playlist has no order of its own: what the list shows, in its order.
                paths = d->libraryShell->shownPaths();
            } else {
                for (const LibraryTrack &track : d->libraryShell->nodeTracks())
                    paths.append(track.path);
            }
            if (!paths.isEmpty())
                d->queue->playNow(paths, 0);
        });

    // PS-COMMANDS: on the library shell's selection, in the order shown; an
    // empty selection does nothing.
    actions->implement(QStringLiteral("track.playNow"), this, [this] {
        const QStringList paths = d->libraryShell->selectedPaths();
        if (!paths.isEmpty())
            d->queue->playNow(paths, 0);
    });
    actions->implement(QStringLiteral("track.queueNext"), this, [this] {
        const QStringList paths = d->libraryShell->selectedPaths();
        if (!paths.isEmpty())
            d->queue->queueNext(paths);
    });
    actions->implement(QStringLiteral("track.queueLast"), this, [this] {
        const QStringList paths = d->libraryShell->selectedPaths();
        if (!paths.isEmpty())
            d->queue->queueLast(paths);
    });

    // PS-PLAYING: whenever the queue's entries change, the Playing Tracks
    // node is told their paths in queue order.
    auto showQueue = [this] {
        QStringList paths;
        for (const PlayQueue::Entry &entry : d->queue->entries())
            paths.append(entry.path);
        d->libraryShell->setPlayingPaths(paths);
    };
    connect(d->queue, &PlayQueue::entriesChanged, this, showQueue);
    showQueue();

    // PS-TITLE: the bar is told the tag title when the track changes and the
    // library knows one; otherwise the bar keeps its own fallback. The bar
    // was connected first, so this runs after the bar's own handler.
    connect(d->player, &Player::trackChanged, this, [this](const QString &path) {
        const QString title = titleFor(path);
        if (!title.isEmpty())
            d->bar->setTrackText(title);
    });

    // PS-COUNT: a play or a skip the player counts goes to the library, at
    // the shell's clock, by its path: the shell looks nothing up for it. A path the library does
    // not know is ignored there.
    // One the library refused is kept and offered again (PendingPlays).
    d->pending = new PendingPlays(library, this);
    connect(d->player, &Player::playCounted, this,
        [this](const QString &path) { d->pending->play(path, d->now()); });
    connect(d->player, &Player::skipCounted, this,
        [this](const QString &path) { d->pending->skip(path, d->now()); });
    connect(d->pending, &PendingPlays::keptChanged, this, [this](int kept) {
        if (kept == 0)
            d->say(tr("The plays and skips that were waiting are counted"));
        else if (kept == 1)
            d->say(tr("The library could not be changed: 1 play or skip is not counted yet and "
                      "will be tried again"));
        else
            d->say(tr("The library could not be changed: %1 plays or skips are not counted yet "
                      "and will be tried again")
                    .arg(kept));
    });
    connect(d->pending, &PendingPlays::oldestDropped, this, [this] {
        d->say(tr("The library could not be changed: more than %1 plays or skips are waiting, "
                  "and the oldest are no longer kept")
                .arg(PendingPlays::kMost));
    });

    // PS-ERROR: the status bar says which file failed and why. Nothing is counted.
    connect(d->player, &Player::playbackError, this,
        [this](const QString &path, const QString &message) {
            // (N-5b round 2) A remote song is named as its catalogue holds it, else "a Navidrome
            // song": never by its id.
            QString name;
            if (remote::claimsRemote(path)) {
                name = titleFor(path);
                if (name.isEmpty())
                    name = QStringLiteral("a Navidrome song");
            } else {
                name = QFileInfo(path).fileName();
            }
            d->lastMessage = QStringLiteral("Cannot play ") + name + QStringLiteral(": ") + message;
            d->window->statusBar()->showMessage(d->lastMessage);
        });
}

PlaybackShell::~PlaybackShell()
{
    // PS-BUILD: the sound stops first. Then the bar leaves the window, which
    // deletes it while the player still exists, and its commands go with it.
    // The shell's own commands go when this object is destroyed.
    d->player->stop();
    d->window->setPanelWidget(MainWindow::Panel::PlayerBar, nullptr);
    delete d;
}

PlayQueue *PlaybackShell::queue() const
{
    return d->queue;
}

Player *PlaybackShell::player() const
{
    return d->player;
}

PlayerBar *PlaybackShell::bar() const
{
    return d->bar;
}

QString PlaybackShell::titleFor(const QString &path) const
{
    // PS-TITLE: "Artist - Title", every artist joined as the tag reader joins
    // them; the title alone without an artist; empty without a title.
    // L-READFAIL 3: a title that cannot be read is empty, as for a path the library does not know.
    // (N-5b round 2) A remote path is asked of the source's catalogue and never of the library.
    if (remote::claimsRemote(path)) {
        if (!d->remoteSource)
            return { };
        const ReadResult held = d->remoteSource->tags(path);
        return held.status == ReadResult::Status::Ok ? nameOf(held.tags) : QString();
    }
    const auto look = d->library->readTrackByPath(path);
    if (look.failed() || !look.value())
        return { };
    return nameOf(look.value()->tags);
}

void PlaybackShell::setRemoteSource(RemoteSource *source)
{
    d->remoteSource = source;
}

RemoteSource *PlaybackShell::remoteSource() const
{
    return d->remoteSource;
}

QString PlaybackShell::lastMessage() const
{
    return d->lastMessage;
}

void PlaybackShell::saveState()
{
    // PS-STORE: the bar's state (PB-STORE). The queue is not remembered.
    d->bar->saveState(*d->settings);
    // PS-COUNT: what is kept is offered once more on the way out.
    d->pending->retry();
}

}
