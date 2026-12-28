#include "shell/remoteshell.h"

#include <QAction>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QStatusBar>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <vector>

#include "actions/actionregistry.h"
#include "navigator/navigatorpanel.h"
#include "remote/reach.h"
#include "remote/remote.h"
#include "remote/remote_p.h"
#include "shell/libraryshell.h"
#include "tracklist/tracklistpage.h"

// Puts the Navidrome servers in the window. Contract: docs/spec/remote.md (RM-NODES, RM-WINDOW,
// RM-STATE). The shell owns no rule of its own: the catalogues, the check and the sync are
// remote::'s; the node and the commands are the library shell's, which this shell is added to.
namespace linuxbee::ui {

namespace {

const QString kRemotePrefix = QStringLiteral("remote:");
const QString kPlaylistPart = QStringLiteral("/playlist:");
const QString kSyncSilent = QStringLiteral("Navidrome did not answer.");

}

struct RemoteShell::Private {
    // One server kept (RM-SAVE): its catalogue, and the check or sync under way.
    struct Entry {
        remote::ServerEntry server;
        std::unique_ptr<remote::Catalogue> catalogue;
        bool open = false;
        QString openError;
        QPointer<remote::Check> check;
        QPointer<remote::Sync> sync;
        bool busy = false; // a check or a sync is under way (one at a time per server)
        int waiting = 0; // requests made meanwhile; each is answered by one cycle of its own
        bool noAnswer = false; // RM-REACH: the last check or sync got none; it is due
        // RM-WINDOW: the whole catalogue as Playing Tracks asked it, held for one read of the node.
        QHash<QString, LibraryTrack> resolved;
        bool resolvedValid = false;
        bool unread = false; // that read failed

        // RM-HELD: the file is looked at until it can be used.
        bool looking = false;
        bool owed = false; // a sync was asked for, or lost, and is to be made then
        bool madeAgain = false; // a lost sync was made again by itself
        int waitMs = 0; // before a sync that was held at its store is made again; 0: none was
        QElapsedTimer sinceHeld;
        int waitTurn = 0; // the newest wait's number; an older timer does nothing
        QString said; // the words last said about the file
        // What was last read, so that a failed read is never "none".
        int count = 0;
        QList<std::pair<QString, QString>> playlists;
        QHash<QString, LibraryTrack> kept; // the songs Playing Tracks showed
    };

    RemoteShell *owner = nullptr;
    LibraryShell *shell = nullptr;
    ActionRegistry *registry = nullptr;
    QSettings *settings = nullptr;
    remote::KeyStore *keys = nullptr;
    remote::Reach *reach = nullptr; // not owned; none until setReach
    QString dataFolder;
    int timeoutMs = 0;
    int reads = 0; // RM-WINDOW: whole catalogues read, for catalogueReads()
    QString message;

    std::vector<std::unique_ptr<Entry>> entries;
    // RM-WINDOW: a remote track's id, below 0, unique across every server and the same for one song
    // wherever it is shown; kept for the life of the shell.
    QHash<QString, qint64> ids;
    qint64 nextId = -1;

    // The remote node last read, so that a library change does not read the catalogue again; it
    // goes with a sync, and with the next node that is not this one.
    QString cachedNode;
    QList<LibraryTrack> cachedTracks;
    bool cachedStale = false; // to be read again; what is here shows if it cannot be
    bool letGoQueued = false;

    QTimer lookTimer; // RM-HELD
    QStringList round; // RM-HELD: the files of this round that are still to be looked at
    int retryMs = 30000;

    // RM-WINDOW: the commands this shell turns off.
    QStringList controlled;
    QSet<QString> turnedOff;
    bool remoteSelected = false;
    bool inRemoteNode = false;

    Entry *find(const QString &key)
    {
        for (const std::unique_ptr<Entry> &entry : entries) {
            if (entry->server.key == key)
                return entry.get();
        }
        return nullptr;
    }

    static QString hostOf(const Entry &entry) { return entry.server.address.host(); }

    qint64 idFor(const QString &path)
    {
        const auto found = ids.constFind(path);
        if (found != ids.constEnd())
            return found.value();
        const qint64 id = nextId--;
        ids.insert(path, id);
        return id;
    }

    // The status bar is the window's: the navigator was handed to it, so it is its top-level
    // widget.
    void show(const QString &text)
    {
        message = text;
        if (auto *window = qobject_cast<QMainWindow *>(shell->navigator()->window()))
            window->statusBar()->showMessage(text);
    }
    void say(const Entry &entry, const QString &words)
    {
        show(RemoteShell::tr("Navidrome (%1): %2").arg(hostOf(entry), words));
    }

    void release(Entry &entry)
    {
        delete entry.check.data();
        delete entry.sync.data();
    }

    // RM-HELD: the same Catalogue at every try: it remembers where a file was.
    void openCatalogue(Entry &entry)
    {
        if (!entry.catalogue)
            entry.catalogue = std::make_unique<remote::Catalogue>();
        entry.open = entry.catalogue->open(dataFolder + QStringLiteral("/remote/")
                + entry.server.key + QStringLiteral("/remote.db"),
            entry.server.key, &entry.openError);
    }

    void arm()
    {
        if (!lookTimer.isActive())
            lookTimer.start(retryMs);
    }

    void lookLater(Entry &entry)
    {
        entry.looking = true;
        arm();
    }

    // The words about a file are said when they are new.
    void sayFile(Entry &entry, const QString &words)
    {
        if (entry.said == words)
            return;
        entry.said = words;
        say(entry, words);
    }

    static QString troubleWords(const Entry &entry)
    {
        return entry.catalogue->trouble() == remote::Catalogue::Trouble::Lost
            ? remote::detail::lossWords(*entry.catalogue)
            : remote::Catalogue::heldWords();
    }

    // Asked after a read: true when what it gave is not the file's answer.
    bool troubled(Entry &entry)
    {
        const remote::Catalogue::Trouble trouble = entry.catalogue->trouble();
        if (trouble == remote::Catalogue::Trouble::None)
            return false;
        if (trouble == remote::Catalogue::Trouble::Lost)
            entry.open = false;
        entry.openError = troubleWords(entry);
        lookLater(entry);
        sayFile(entry, entry.openError);
        return true;
    }

    // RM-HELD: whether a sync could be stored now. A server whose file cannot be used is
    // remembered, and the words are said.
    bool writable(Entry &entry)
    {
        const bool reopen = !entry.open;
        if (reopen)
            openCatalogue(entry);
        bool can = false;
        if (entry.open) {
            can = entry.catalogue->canWrite();
            if (!can) {
                entry.openError = troubleWords(entry);
                if (entry.catalogue->trouble() == remote::Catalogue::Trouble::Lost)
                    entry.open = false;
            }
        }
        if (reopen && entry.open)
            refill(entry);
        if (can && entry.open) {
            entry.looking = false;
            entry.owed = false; // this sync is the one that was owed
            entry.said.clear();
            return true;
        }
        entry.owed = true;
        lookLater(entry);
        entry.said = entry.openError;
        say(entry, entry.openError); // a sync asked for is always answered
        return false;
    }

    // RM-HELD: the look. The server is asked nothing by it. It takes one file at a time, with the
    // event loop between two, and every one of them in a round.
    void look()
    {
        if (!round.isEmpty())
            return; // the round under way arms the timer at its end
        for (const std::unique_ptr<Entry> &entry : entries) {
            if (entry->looking && !entry->busy)
                round.append(entry->server.key);
        }
        lookNext();
    }

    void lookNext()
    {
        if (!round.isEmpty())
            lookAt(round.takeFirst());
        if (!round.isEmpty()) {
            QTimer::singleShot(0, owner, [this] { lookNext(); });
            return;
        }
        for (const std::unique_ptr<Entry> &entry : entries) {
            if (entry->looking) {
                lookTimer.start(retryMs);
                break;
            }
        }
    }

    void lookAt(const QString &key)
    {
        Entry *entry = find(key);
        if (!entry || !entry->looking || entry->busy)
            return;
        const remote::ServerList list(settings, keys);
        const QList<remote::ServerEntry> held = list.servers();
        if (std::none_of(held.cbegin(), held.cend(),
                [&key](const remote::ServerEntry &s) { return s.key == key; })) {
            entry->looking = false;
            entry->owed = false;
            return;
        }
        const bool reopen = !entry->open;
        if (reopen)
            openCatalogue(*entry);
        if (!entry->open) {
            sayFile(*entry, entry->openError);
            return;
        }
        if (!entry->catalogue->canWrite()) {
            entry->openError = troubleWords(*entry);
            sayFile(*entry, entry->openError);
            if (entry->catalogue->trouble() == remote::Catalogue::Trouble::Lost)
                entry->open = false;
            else if (reopen)
                refill(*entry); // it can be read
            return;
        }
        entry->looking = false;
        refill(*entry);
        entry = find(key);
        if (!entry)
            return;
        if (!entry->open) {
            // Opened, and lost at its first reading: not opened again by itself.
            if (reopen) {
                entry->looking = false;
                entry->owed = false;
            }
            return;
        }
        if (entry->looking)
            return; // held again as it was read
        entry->said.clear();
        if (entry->owed)
            makeOwed(*entry);
    }

    // RM-HELD: the sync that is owed, now, or when its wait is over. A sync that was held as it was
    // stored read the whole server for nothing: each one in a row waits twice as long, to half an
    // hour.
    void makeOwed(Entry &entry)
    {
        const QString key = entry.server.key;
        const qint64 left = entry.waitMs > 0 ? entry.waitMs - entry.sinceHeld.elapsed() : 0;
        if (left <= 0) {
            entry.owed = false;
            request(key);
            return;
        }
        // A wait set before a refresh by hand is longer than the one that counts now.
        const int turn = ++entry.waitTurn;
        QTimer::singleShot(int(left), owner, [this, key, turn] {
            Entry *entry = find(key);
            if (!entry || entry->waitTurn != turn)
                return;
            // Held meanwhile: the look makes it.
            if (!entry->owed || entry->busy || entry->looking)
                return;
            makeOwed(*entry);
        });
    }

    // The servers as the settings hold them now: a catalogue is opened for each new one, and one
    // taken out in Preferences goes. The order is the list's.
    void refreshList()
    {
        const remote::ServerList list(settings, keys);
        const QList<remote::ServerEntry> held = list.servers();
        std::vector<std::unique_ptr<Entry>> ordered;
        for (const remote::ServerEntry &server : held) {
            std::unique_ptr<Entry> entry;
            const auto at = std::find_if(entries.begin(), entries.end(),
                [&server](const std::unique_ptr<Entry> &e) { return e->server.key == server.key; });
            if (at != entries.end()) {
                entry = std::move(*at);
                entries.erase(at);
            } else {
                entry = std::make_unique<Entry>();
                entry->server = server;
                openCatalogue(*entry);
                if (!entry->open)
                    lookLater(*entry);
            }
            entry->server = server;
            ordered.push_back(std::move(entry));
        }
        for (const std::unique_ptr<Entry> &gone : entries)
            release(*gone);
        entries = std::move(ordered);
    }

    // RM-NODES: the navigator is told what every catalogue holds.
    // With `only`, that server's file is read, and the others give what was last read.
    void publishNodes(const Entry *only = nullptr)
    {
        QList<NavigatorPanel::RemoteNode> nodes;
        for (const std::unique_ptr<Entry> &entry : entries) {
            NavigatorPanel::RemoteNode node;
            node.key = entry->server.key;
            node.title = RemoteShell::tr("Navidrome (%1)").arg(hostOf(*entry));
            if (entry->open && (!only || entry.get() == only)) {
                const int count = entry->catalogue->songCount();
                if (!troubled(*entry)) {
                    const QList<std::pair<QString, QString>> playlists
                        = entry->catalogue->playlists();
                    if (!troubled(*entry)) {
                        entry->count = count;
                        entry->playlists = playlists;
                    }
                }
            }
            node.count = entry->count;
            node.playlists = entry->playlists;
            nodes.append(node);
        }
        shell->navigator()->setRemoteNodes(nodes);
    }

    // RM-NODES: the node's tracks. A node that is not a server's is not this source's.
    bool nodeSource(const QString &node, QList<LibraryTrack> *tracks)
    {
        if (!node.startsWith(kRemotePrefix)) {
            cachedNode.clear();
            cachedTracks.clear();
            return false;
        }
        if (cachedNode == node && !cachedStale) {
            *tracks = cachedTracks;
            return true;
        }
        if (cachedNode != node) {
            cachedNode.clear();
            cachedTracks.clear();
        }
        QString key = node.mid(kRemotePrefix.size());
        QString playlist;
        if (const qsizetype at = key.indexOf(kPlaylistPart); at >= 0) {
            playlist = key.mid(at + kPlaylistPart.size());
            key.truncate(at);
        }
        QList<LibraryTrack> out;
        Entry *entry = find(key);
        bool failed = entry && !entry->open;
        if (entry && entry->open) {
            if (playlist.isEmpty()) {
                // D40: the whole catalogue, once for the node; the ids are given as it is read.
                ++reads;
                out = entry->catalogue->tracks();
                failed = troubled(*entry);
                for (LibraryTrack &track : out)
                    track.id = idFor(track.path);
            } else {
                // T-GIVEN: the playlist's own order. A track is listed once, as in a local
                // playlist; a song the catalogue no longer holds is passed over.
                QSet<qint64> seen;
                const QStringList songs = entry->catalogue->playlistSongs(playlist);
                failed = troubled(*entry);
                for (const QString &songId : songs) {
                    if (failed)
                        break;
                    std::optional<LibraryTrack> track = entry->catalogue->track(songId);
                    failed = troubled(*entry);
                    if (!track)
                        continue;
                    track->id = idFor(track->path);
                    if (seen.contains(track->id))
                        continue;
                    seen.insert(track->id);
                    out.append(*track);
                }
            }
        }
        // Opened with nothing to show, for a file that cannot be read: the bar says why, though it
        // did before (another line may have come since).
        if (failed && cachedNode != node)
            say(*entry, entry->openError);
        cachedNode = node;
        // What was here stays when the file cannot be read; another node has nothing to show.
        if (!failed)
            cachedTracks = out;
        cachedStale = failed;
        *tracks = cachedTracks;
        return true;
    }

    // RM-WINDOW: a remote path in Playing Tracks. Each server's catalogue is read at most once for
    // the whole node, not once per row: the first row asks, the rest are looked up, and what was
    // read goes at the end of the node's read.
    std::optional<LibraryTrack> resolve(const QString &path)
    {
        const std::optional<std::pair<QString, QString>> parsed = remote::parseSongUri(path);
        if (!parsed)
            return std::nullopt;
        Entry *entry = find(parsed->first);
        if (!entry)
            return std::nullopt;
        if (!entry->resolvedValid) {
            QList<LibraryTrack> all;
            entry->unread = !entry->open;
            if (entry->open) {
                ++reads;
                all = entry->catalogue->tracks();
                entry->unread = troubled(*entry);
            }
            entry->resolved.clear();
            entry->resolved.reserve(all.size());
            for (LibraryTrack track : all) {
                track.id = idFor(track.path);
                entry->resolved.insert(track.path, track);
            }
            entry->resolvedValid = true;
            if (!letGoQueued) {
                letGoQueued = true;
                QMetaObject::invokeMethod(
                    owner,
                    [this] {
                        letGoQueued = false;
                        letGoResolved();
                    },
                    Qt::QueuedConnection);
            }
        }
        const QString uri = remote::songUri(parsed->first, parsed->second);
        const QHash<QString, LibraryTrack> &from = entry->unread ? entry->kept : entry->resolved;
        const auto found = from.constFind(uri);
        if (found == from.constEnd())
            return std::nullopt;
        const LibraryTrack track = found.value();
        entry->kept.insert(uri, track);
        return track;
    }

    void letGoResolved()
    {
        for (const std::unique_ptr<Entry> &entry : entries) {
            entry->resolved.clear();
            entry->resolvedValid = false;
        }
    }

    // ---- RM-WINDOW: the commands -------------------------------------------------------------

    bool wantsOff(const QString &id) const
    {
        if (id == QStringLiteral("file.remove"))
            return inRemoteNode; // in Playing Tracks, Remove keeps its own meaning
        return remoteSelected;
    }

    void applyCommands()
    {
        for (const QString &id : std::as_const(controlled)) {
            QAction *action = registry->action(id);
            if (!action)
                continue;
            if (wantsOff(id)) {
                turnedOff.insert(id);
                if (action->isEnabled())
                    action->setEnabled(false);
            } else if (turnedOff.remove(id) && registry->isImplemented(id)) {
                action->setEnabled(true);
            }
        }
    }

    // Read at a selection change and at a node change, from the tracks the shell already holds.
    void updateCommands()
    {
        bool anyRemote = false;
        const QStringList paths = shell->selectedPaths();
        for (const QString &path : paths) {
            if (remote::isRemote(path)) {
                anyRemote = true;
                break;
            }
        }
        remoteSelected = anyRemote;
        inRemoteNode = shell->currentNode().startsWith(kRemotePrefix);
        applyCommands();
    }

    // ---- RM-NODES, RM-STATE: the sync
    // ------------------------------------------------------------

    // A sync asked for by hand: a lost one may be made again by itself once more.
    void byHand(const QString &key)
    {
        if (Entry *entry = find(key)) {
            entry->madeAgain = false;
            entry->waitMs = 0;
        }
        request(key);
    }

    void request(const QString &key)
    {
        Entry *entry = find(key);
        if (!entry)
            return;
        if (entry->busy) {
            ++entry->waiting; // one server is asked one thing at a time; this one follows
            return;
        }
        begin(*entry);
    }

    // The end of one cycle: synced() once, and the next request waiting, if any.
    void finish(const QString &key, bool completed)
    {
        Entry *entry = find(key);
        if (!entry)
            return;
        entry->busy = false;
        emit owner->synced(key, completed);
        entry = find(key); // a listener may have changed the list
        if (entry && !entry->busy && entry->waiting > 0) {
            --entry->waiting;
            begin(*entry);
        }
    }

    // A cycle that asked nothing ends from the event loop, so that synced() never comes from inside
    // syncAll().
    void finishLater(const QString &key, bool completed)
    {
        QMetaObject::invokeMethod(
            owner, [this, key, completed] { finish(key, completed); }, Qt::QueuedConnection);
    }

    void begin(Entry &entry)
    {
        entry.busy = true;
        const QString key = entry.server.key;
        // The state as the settings hold it now: Preferences may have changed it.
        const remote::ServerList list(settings, keys);
        const QList<remote::ServerEntry> held = list.servers();
        const auto listed = std::find_if(held.cbegin(), held.cend(),
            [&key](const remote::ServerEntry &s) { return s.key == key; });
        if (listed == held.cend())
            return finishLater(key, false);
        entry.server = *listed;
        // RM-STATE: a refused server is asked nothing, neither a check nor a sync.
        if (entry.server.state == remote::ServerEntry::State::Refused) {
            say(entry, RemoteShell::tr("Navidrome refused the key."));
            return finishLater(key, false);
        }
        // RM-HELD: no sync is begun while the file cannot be written.
        if (!writable(entry))
            return finishLater(key, false);
        QString error;
        const std::optional<remote::Server> server = list.server(key, &error);
        if (!server) {
            say(entry, RemoteShell::tr("The key could not be read: %1").arg(error));
            return finishLater(key, false);
        }
        if (entry.server.state == remote::ServerEntry::State::NotChecked)
            check(entry, *server);
        else
            sync(entry, *server);
    }

    // RM-REACH: what a check or a sync found. An answer that is not Navidrome's says neither.
    // Reach's signals come from in here.
    void tell(Entry &entry, bool none, bool answered, bool keyRefused)
    {
        entry.noAnswer = none;
        if (!reach)
            return;
        const QString key = entry.server.key;
        if (none)
            reach->noAnswer(key);
        else if (answered)
            reach->answered(key, keyRefused);
    }

    // RM-REACH: the server is back. A check or sync that got no answer is made again, once; one
    // under way says for itself how it went.
    void serverBack(const QString &key)
    {
        Entry *entry = find(key);
        if (!entry || !entry->noAnswer || entry->busy)
            return;
        entry->noAnswer = false;
        request(key);
    }

    // RM-REACH, RM-STATE: back, it refuses the key: marked and said, and nothing follows.
    void serverRefused(const QString &key)
    {
        Entry *entry = find(key);
        if (!entry)
            return;
        remote::ServerList list(settings, keys);
        list.setState(key, remote::ServerEntry::State::Refused);
        entry->server.state = remote::ServerEntry::State::Refused;
        entry->noAnswer = false;
        say(*entry, RemoteShell::tr("Navidrome refused the key."));
    }

    // RM-STATE: a server not checked is checked once before its first sync.
    void check(Entry &entry, const remote::Server &server)
    {
        const QString key = entry.server.key;
        auto *run = new remote::Check(server, owner);
        if (timeoutMs > 0)
            run->setTimeoutMs(timeoutMs);
        entry.check = run;
        QObject::connect(run, &remote::Check::finished, owner,
            [this, key, server, run](bool ok, bool keyRefused, const QString &words) {
                const bool silent = run->unreachable();
                const bool none = silent || run->property("gateway").toBool();
                const bool answered = ok || keyRefused || run->property("answered").toBool();
                run->deleteLater();
                Entry *entry = find(key);
                if (!entry)
                    return;
                tell(*entry, none, answered, keyRefused); // before synced()
                entry = find(key); // a listener may have changed the list
                if (!entry)
                    return;
                remote::ServerList list(settings, keys);
                if (ok) {
                    // Answered: checked, and the sync follows.
                    list.setState(key, remote::ServerEntry::State::Checked);
                    entry->server.state = remote::ServerEntry::State::Checked;
                    if (!writable(*entry))
                        return finish(key, false);
                    sync(*entry, server);
                    return;
                }
                if (keyRefused) {
                    list.setState(key, remote::ServerEntry::State::Refused);
                    entry->server.state = remote::ServerEntry::State::Refused;
                    say(*entry, RemoteShell::tr("Navidrome refused the key."));
                } else if (silent) {
                    say(*entry,
                        RemoteShell::tr(
                            "Navidrome did not answer. Showing what was synced before."));
                } else {
                    say(*entry, words);
                }
                finish(key, false); // otherwise it stays not checked, and no sync
            });
        run->start();
    }

    void sync(Entry &entry, const remote::Server &server)
    {
        const QString key = entry.server.key;
        auto *run = new remote::Sync(server, entry.catalogue.get(), owner);
        if (timeoutMs > 0)
            run->setTimeoutMs(timeoutMs);
        entry.sync = run;
        QObject::connect(run, &remote::Sync::finished, owner,
            [this, key, run](const remote::SyncReport &report) {
                const bool refused = run->refusedByServer();
                const bool answered
                    = report.completed || refused || run->property("answered").toBool();
                run->deleteLater();
                Entry *entry = find(key);
                if (!entry)
                    return;
                // Before a listener reads anything: what the store met.
                const remote::Catalogue::Trouble met = entry->catalogue->trouble();
                const bool lost = met == remote::Catalogue::Trouble::Lost;
                const QString lostWords
                    = lost ? remote::detail::lossWords(*entry->catalogue) : QString();
                tell(*entry, report.noAnswer, answered, refused); // before synced()
                entry = find(key); // a listener may have changed the list
                if (!entry)
                    return;
                remote::ServerList list(settings, keys);
                QString words;
                if (refused) {
                    // RM-AUTH: nothing more is asked until the server is added again.
                    list.setState(key, remote::ServerEntry::State::Refused);
                    entry->server.state = remote::ServerEntry::State::Refused;
                    words = RemoteShell::tr("Navidrome refused the key.");
                } else if (report.completed) {
                    entry->madeAgain = false;
                    entry->waitMs = 0;
                    entry->owed = false;
                    entry->said.clear();
                    // A refusal heard while this ran stays.
                    if (entry->server.state == remote::ServerEntry::State::NotChecked) {
                        list.setState(key, remote::ServerEntry::State::Checked);
                        entry->server.state = remote::ServerEntry::State::Checked;
                    }
                    words = RemoteShell::tr("%1 songs.").arg(report.songs);
                    if (report.removalsHeld)
                        words += RemoteShell::tr(" Fewer songs were read than Navidrome counts, so "
                                                 "nothing was removed.");
                } else if (lost) {
                    // RM-HELD: made again once by itself, when the file can be opened.
                    entry->open = false;
                    entry->openError = lostWords;
                    if (!entry->madeAgain) {
                        entry->madeAgain = true;
                        entry->owed = true;
                    }
                    lookLater(*entry);
                    words = entry->said = lostWords;
                } else if (report.notStored) {
                    entry->owed = true;
                    entry->waitMs
                        = entry->waitMs > 0 ? std::min(entry->waitMs * 2, 60 * retryMs) : retryMs;
                    entry->sinceHeld.start();
                    lookLater(*entry);
                    words = entry->said = report.refused;
                } else if (report.refused == kSyncSilent) {
                    words = RemoteShell::tr("Navidrome did not answer. Showing what was synced "
                                            "before.");
                } else {
                    words = report.refused;
                }
                // A file that is lost or held is not read here: each read would wait again. What a
                // sync stored in it is read by the look.
                if (met == remote::Catalogue::Trouble::None && !report.notStored) {
                    refill(*entry);
                } else if (report.completed) {
                    cachedStale = true;
                    if (lost) {
                        entry->open = false;
                        entry->openError = lostWords;
                    }
                    lookLater(*entry);
                }
                say(*entry, words);
                finish(key, report.completed);
            });
        run->start();
    }

    // What the sync wrote, or a file that can be used again, is on the navigator, and the node on
    // show is read again. Only a node that can hold remote tracks is: a library section is not read
    // for a sync.
    // RM-HELD: only this server's file is read; each other one that is held would be waited for.
    void refill(const Entry &entry)
    {
        cachedStale = true;
        letGoResolved();
        publishNodes(&entry);
        const QString node = shell->currentNode();
        if (node == kRemotePrefix + entry.server.key
            || node.startsWith(kRemotePrefix + entry.server.key + QLatin1Char('/'))
            || node == QStringLiteral("playing"))
            shell->reloadNode();
    }
};

RemoteShell::RemoteShell(LibraryShell *shell, QSettings *settings, remote::KeyStore *keys,
    const QString &dataFolder, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->shell = shell;
    d->registry = shell->actionRegistry();
    d->settings = settings;
    d->keys = keys;
    d->dataFolder = dataFolder;
    d->lookTimer.setSingleShot(true);
    connect(&d->lookTimer, &QTimer::timeout, this, [this] { d->look(); });

    // RM-NODES: the nodes show what each catalogue holds, at once and without the network.
    d->refreshList();
    d->publishNodes();

    // The sources, asked for the node and for a path of Playing Tracks. A shell destroyed first
    // leaves them answering nothing.
    QPointer<RemoteShell> self(this);
    shell->addPathResolver([self](const QString &path) -> std::optional<LibraryTrack> {
        return self ? self->d->resolve(path) : std::nullopt;
    });
    shell->addNodeSource([self](const QString &node, QList<LibraryTrack> *tracks) {
        return self && self->d->nodeSource(node, tracks);
    });

    // RM-WINDOW (N4-LOCKS): the off-list is open. Every command is controlled but the read-only
    // ones, which act on no selected track: the player's controls, help and view as a whole, and
    // these named ids.
    const QSet<QString> readOnly {
        QStringLiteral("edit.find"),
        QStringLiteral("edit.preferences"),
        QStringLiteral("edit.selectAll"),
        QStringLiteral("file.addFiles"),
        QStringLiteral("file.library.import"),
        QStringLiteral("file.library.relink"),
        QStringLiteral("file.library.statistics"),
        QStringLiteral("file.playlists.import"),
        QStringLiteral("file.playlists.new"),
        QStringLiteral("file.playlists.newAuto"),
        QStringLiteral("file.quit"),
        QStringLiteral("file.scanFolders"),
        QStringLiteral("file.scanStop"),
        QStringLiteral("tools.rescanAll"),
        // (N-5c) they change no file, and a remote track plays (RM-PLAY)
        QStringLiteral("track.playNow"),
        QStringLiteral("track.queueNext"),
        QStringLiteral("track.queueLast"),
    };
    for (const QString &id : d->registry->ids()) {
        const bool stays = readOnly.contains(id) || id.startsWith(QStringLiteral("controls."))
            || id.startsWith(QStringLiteral("help.")) || id.startsWith(QStringLiteral("view."));
        if (!stays)
            d->controlled.append(id);
    }
    // A command another shell implements later is enabled by the registry; it is turned off again
    // while it is to be off.
    for (const QString &id : std::as_const(d->controlled)) {
        QAction *action = d->registry->action(id);
        if (!action)
            continue;
        connect(action, &QAction::changed, this, [this, id, action] {
            if (d->wantsOff(id) && action->isEnabled()) {
                d->turnedOff.insert(id);
                action->setEnabled(false);
            }
        });
    }
    connect(shell->trackList(), &TrackListPage::selectionChanged, this,
        [this] { d->updateCommands(); });
    connect(shell, &LibraryShell::nodeTracksChanged, this, [this] {
        d->letGoResolved();
        d->updateCommands();
    });
    connect(
        shell->navigator(), &NavigatorPanel::nodeSelected, this, [this] { d->updateCommands(); });
    d->updateCommands();

    // RM-NODES: View > Refresh on a remote node syncs that node's server; on any other node it
    // syncs nothing (the library shell's own handler reads the node).
    if (QAction *refresh = d->registry->action(QStringLiteral("view.refresh"))) {
        connect(refresh, &QAction::triggered, this, [this] {
            const QString node = d->shell->currentNode();
            if (!node.startsWith(kRemotePrefix))
                return;
            QString key = node.mid(kRemotePrefix.size());
            if (const qsizetype at = key.indexOf(kPlaylistPart); at >= 0)
                key.truncate(at);
            d->byHand(key);
        });
    }
}

RemoteShell::~RemoteShell()
{
    // A check or a sync ends before the catalogue it writes to. The commands this shell turned off
    // are given back.
    for (const std::unique_ptr<Private::Entry> &entry : d->entries)
        d->release(*entry);
    d->remoteSelected = false;
    d->inRemoteNode = false;
    d->applyCommands();
}

void RemoteShell::syncAll()
{
    // RM-NODES: every server in the settings now, one cycle each; synced() comes for each.
    d->refreshList();
    d->publishNodes();
    QStringList keysNow;
    for (const std::unique_ptr<Private::Entry> &entry : d->entries)
        keysNow.append(entry->server.key);
    for (const QString &key : std::as_const(keysNow))
        d->byHand(key);
}

QString RemoteShell::lastMessage() const
{
    return d->message;
}

int RemoteShell::catalogueReads() const
{
    return d->reads;
}

void RemoteShell::setTimeoutMs(int ms)
{
    d->timeoutMs = ms;
}

void RemoteShell::setHeldRetryMs(int ms)
{
    d->retryMs = ms;
    if (d->lookTimer.isActive())
        d->lookTimer.start(ms);
}

void RemoteShell::setReach(remote::Reach *reach)
{
    d->reach = reach;
    if (!reach)
        return;
    connect(reach, &remote::Reach::back, this, [this](const QString &key) { d->serverBack(key); });
    connect(reach, &remote::Reach::keyRefused, this,
        [this](const QString &key) { d->serverRefused(key); });
}

}
