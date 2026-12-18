#pragma once
#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

#include "library/library.h"
#include "playlists/playliststore.h"

class QSettings;
class QWidget;

// Puts the library on screen: the navigator in the left panel, the track
// list in the middle, and the File and Send To commands that act on them.
// Contract: docs/spec/library-shell.md (SH-x). It owns no rule of its own;
// it connects parts that do.
namespace linuxbee::ui {

class ActionRegistry;
class MainWindow;
class NavigatorPanel;
class TrackListModel;
class TrackListPage;

// What the shell must ask the outside world. Tests replace all three.
struct ShellHooks {
    std::function<QStringList()> chooseFolders; // for "Scan Folders"; empty: the user cancelled
    std::function<QStringList()> chooseFiles; // for "Add Files"
    std::function<QDateTime()> now; // UTC
    // SH-DELETE: a yes-or-no question before files are moved to the trash. Without it: a dialog.
    std::function<bool(const QString &question)> confirm;
};

class ScanRunner;

class LibraryShell : public QObject {
    Q_OBJECT
public:
    // Nothing handed in is owned; all of it must outlive the shell.
    LibraryShell(MainWindow *window, ActionRegistry *actions, Library *library,
        PlaylistStore *playlists, QSettings *settings, ShellHooks hooks, QObject *parent = nullptr);
    ~LibraryShell() override;

    NavigatorPanel *navigator() const;
    TrackListModel *model() const;
    TrackListPage *trackList() const;

    QString currentNode() const; // SH-NODE
    QList<qint64> selectedTrackIds() const; // in the order shown
    QStringList selectedPaths() const;
    QStringList shownPaths() const; // every row of the list, in the order shown
    QString lastMessage() const; // SH-MESSAGE: what the status bar was last told
    // RM-WINDOW (N-4): the registry the shell's commands are in, for the shell that turns some of
    // them off for remote tracks.
    ActionRegistry *actionRegistry() const;
    ScanRunner *scanner() const; // SR-SHELL: the runner "Scan Folders" goes through

    // SH-NODE: what the "Playing Tracks" node shows. The player assembly calls
    // this whenever the play queue changes.
    void setPlayingPaths(const QStringList &paths);

    // SH-SEARCH: gives the track list what the settings say of accents
    // (library/searchIgnoresAccents). Done when the shell is made; call it again after the settings
    // change.
    void readSearchSettings();

    // SH-EXTEND: for the plans that add to what the shell shows.
    QList<LibraryTrack> nodeTracks() const; // what the node holds, before narrowing and search
    int keptSectionCount() const; // SH-KEEP: how many sections' tracks are kept now
    // Only tracks for which `keep` answers true are listed. Empty: all of them.
    void setNarrowing(std::function<bool(const LibraryTrack &)> keep);
    // A widget shown to the left of the track list. The shell owns it from
    // then on; another one, or null, deletes it.
    void setBrowser(QWidget *browser);
    QWidget *browser() const;
    // Asked, in the order added, for the tracks of a node before the shell
    // looks itself. True: `tracks` are the node's tracks.
    using NodeSource = std::function<bool(const QString &nodeId, QList<LibraryTrack> *tracks)>;
    void addNodeSource(NodeSource source);
    // RM-WINDOW (N-4): asked, in the order added, for a path the library does not hold (a remote
    // track's, in Playing Tracks). An empty answer: not known here either.
    using PathResolver = std::function<std::optional<LibraryTrack>(const QString &path)>;
    void addPathResolver(PathResolver resolver);
    void reloadNode(); // the node's tracks are read again

    void saveState(); // SH-STORE

signals:
    // The user activated a track: `paths` is the list as shown, `index` the row.
    void playRequested(const QStringList &paths, int index);
    void nodeTracksChanged(); // SH-EXTEND: nodeTracks() may answer differently now
    // SH-DELETE: these files went to the trash and their tracks left the library.
    void filesTrashed(const QStringList &paths);
    // SH-REMOVE: the Delete key in Playing Tracks; these tracks are to leave the queue.
    void queueRemovalRequested(const QStringList &paths);

private:
    struct Private;
    Private *d;

    // Private helpers, defined in libraryshell.cpp (the state lives in
    // libraryshell_p.h; the commands are registered in
    // libraryshell_commands.cpp).
    void registerShellCommands();
    void onNodeSelected(const QString &nodeId);
    void showNode(); // list the chosen node's tracks (SH-NODE, SH-EXTEND)
    QList<LibraryTrack> readNodeTracks() const; // sources first, then SH-NODE
    QList<LibraryTrack> playlistTracks(const QString &id) const;
    QList<LibraryTrack> playingTracks() const;
    void refreshCounts(); // SH-COUNTS
    QStringList playlistIds() const;
    void onLibraryChanged(const QList<qint64> &ids); // SH-LIVE
    void applyLibraryDelta(
        const QList<qint64> &ids, const QString &section); // SH-LIVE on a library node
    void onPlaylistsChanged(); // SH-LIVE
    void onPlaylistTracksChanged(const QString &id); // SH-LIVE
    void showMessage(const QString &text); // SH-MESSAGE
    void scanFolders(); // SH-COMMANDS
    void addFiles(); // SH-COMMANDS
    void removeSelected(); // SH-COMMANDS
    void deleteSelected(); // SH-DELETE: the selected files go to the trash, after a question
    void sendToSection(const QString &section); // SH-COMMANDS
    QString targetSection() const; // the library section on show, else Music
    void refreshAll(); // view.refresh: counts, playlists, the node
};

}
