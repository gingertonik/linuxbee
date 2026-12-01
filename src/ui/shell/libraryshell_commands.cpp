#include "shell/libraryshell.h"
#include "shell/libraryshell_p.h"

#include "actions/actionregistry.h"
#include "files/trash.h"
#include "files/trashtidy.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "shell/scanrunner.h"
#include "tracklist/tracklistmodel.h"
#include "tracklist/tracklistpage.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLineEdit>
#include <QMessageBox>
#include <QSet>
#include <QStatusBar>

// Plan 30: SH-COMMANDS registers every command in task 2; each behaviour
// lands in its own task. Contract: docs/spec/library-shell.md.
namespace linuxbee::ui {

void LibraryShell::registerShellCommands()
{
    // SH-COMMANDS: the shell is the context of every command, so destroying
    // the shell frees them (SH-BUILD).
    d->actions->implement(QStringLiteral("file.scanFolders"), this, [this] { scanFolders(); });
    d->actions->implement(QStringLiteral("file.addFiles"), this, [this] { addFiles(); });
    d->actions->implement(QStringLiteral("file.remove"), this, [this] { removeSelected(); });
    d->actions->implement(QStringLiteral("file.delete"), this, [this] { deleteSelected(); });
    d->actions->implement(QStringLiteral("track.sendToInbox"), this,
        [this] { sendToSection(QStringLiteral("Inbox")); });
    d->actions->implement(QStringLiteral("track.sendToMusic"), this,
        [this] { sendToSection(QStringLiteral("Music")); });
    d->actions->implement(QStringLiteral("track.sendToAudiobooks"), this,
        [this] { sendToSection(QStringLiteral("Audiobooks")); });
    // SH-COMMANDS: view.refresh — counts, playlists and the node's tracks
    // are read again (refreshAll); the search text is the user's and stays,
    // because showNode() never touches the box. Task 7's gate is
    // `searchAndFind stored`.
    d->actions->implement(QStringLiteral("view.refresh"), this, [this] { refreshAll(); });
    // T-PAGE: the track list page implements edit.find itself (focus with
    // the text selected); the registry keeps the first implementation, and
    // it is freed with the page, which the window owns. SH-COMMANDS:
    // edit.find puts the keyboard focus in the list's search box.
    d->actions->implement(QStringLiteral("edit.find"), this, [this] {
        // The fallback, used only when no page answered the command first.
        if (QWidget *box = d->page->findChild<QLineEdit *>(QStringLiteral("searchBox")))
            box->setFocus();
    });
}

QString LibraryShell::targetSection() const
{
    // SH-COMMANDS: new files go to the section on show; Music when the node
    // is not a library section.
    if (const QString section = sectionOf(d->node); !section.isEmpty())
        return section;
    return kMusicSection;
}

void LibraryShell::showMessage(const QString &text)
{
    // SH-MESSAGE: one line in the window's status bar, kept as lastMessage().
    d->message = text;
    // SH-SCAN-DETAILS: a line of the shell's own takes the scan's tooltip away.
    d->window->statusBar()->setToolTip(QString());
    d->window->statusBar()->showMessage(text);
}

void LibraryShell::scanFolders()
{
    // SH-COMMANDS: a chooser that answers nothing ends the command, quietly.
    if (!d->hooks.chooseFolders || !d->hooks.now)
        return;
    const QStringList folders = d->hooks.chooseFolders();
    if (folders.isEmpty())
        return;
    ScanOptions options;
    options.category = targetSection();
    options.now = d->hooks.now();
    // SR-SHELL: the command comes back at once; the runner's signals say the rest.
    d->scanner->scan(folders, options);
    showMessage(tr("Scan started"));
}

void LibraryShell::addFiles()
{
    // SH-COMMANDS: Add Files, the same section rule.
    if (!d->hooks.chooseFiles || !d->hooks.now)
        return;
    const QStringList files = d->hooks.chooseFiles();
    if (files.isEmpty())
        return;
    const QString section = targetSection();
    const QDateTime now = d->hooks.now();
    int added = 0;
    for (const QString &path : files) {
        if (d->library->addFile(path, section, now) != 0)
            ++added;
    }
    showMessage(tr("Added %1 of %2 files").arg(added).arg(files.size()));
}

void LibraryShell::removeSelected()
{
    // SH-COMMANDS: Remove from Library. The three commands on the selection
    // do nothing, without a message, when nothing is selected. No file is
    // deleted from the disk.
    const QList<qint64> ids = d->page->selectedTrackIds();
    if (ids.isEmpty())
        return;

    // SH-REMOVE: in Playing Tracks the playback shell is asked to take the tracks out of the
    // queue, once, with their paths in the order shown. Nothing is asked, said or removed here.
    if (d->node == QStringLiteral("playing")) {
        emit queueRemovalRequested(selectedPaths());
        return;
    }

    // SH-REMOVE: in a playlist the tracks leave the playlist, in one change, and nothing is
    // asked. The library and the files are not touched.
    if (const QString playlist = playlistOf(d->node); !playlist.isEmpty()) {
        // Y-EDIT: a playlist the store will not edit is not asked to; the list stays as it is.
        if (const QString problem = d->playlists->editProblem(playlist); !problem.isEmpty()) {
            showMessage(tr("Could not remove from the playlist: %1").arg(problem));
            return;
        }
        // L-READFAIL 3: a track that cannot be looked up is not "not in the library": the command
        // refuses before it changes the playlist, and says so each time.
        QSet<QString> selected;
        for (const qint64 id : ids) {
            const auto look = d->library->readTrack(id);
            if (look.failed()) {
                showMessage(
                    tr("Could not remove from the playlist: the library could not be read"));
                return;
            }
            if (const std::optional<LibraryTrack> &track = look.value())
                selected.insert(track->path);
        }
        const QStringList entries = d->playlists->tracks(playlist);
        QList<int> positions;
        for (int i = 0; i < entries.size(); ++i) {
            if (selected.contains(entries.at(i)))
                positions.append(i);
        }
        if (positions.isEmpty())
            return;
        // "Removed" is said only when the store removed something.
        if (d->playlists->removeAt(playlist, positions) == 0) {
            showMessage(tr("Could not remove from the playlist: the file could not be written"));
            return;
        }
        const qsizetype n = selected.size();
        showMessage(n == 1 ? tr("Removed 1 track from the playlist")
                           : tr("Removed %1 tracks from the playlist").arg(n));
        return;
    }

    // SH-REMOVE: anywhere else it asks first; No is the default and ends the command.
    const QString question = ids.size() == 1
        ? tr("Remove 1 track from the library? The file stays. Its play count and date added are "
             "lost.")
        : tr("Remove %1 tracks from the library? The files stay. Their play counts and dates added "
             "are lost.")
              .arg(ids.size());
    const bool yes = d->hooks.confirm
        ? d->hooks.confirm(question)
        : QMessageBox::question(d->window, tr("Remove from Library"), question,
              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes;
    if (!yes)
        return;
    // SH-FAILED: the library says `failed` during its own call when the database refused it.
    bool refused = false;
    const QMetaObject::Connection listening
        = connect(d->library, &Library::failed, this, [&refused] { refused = true; });
    const int removed = d->library->remove(ids);
    disconnect(listening);
    if (refused) {
        showMessage(ids.size() == 1
                ? tr("The library could not be changed: the track was not removed")
                : tr("The library could not be changed: none of the %1 tracks was removed")
                      .arg(ids.size()));
        return;
    }
    showMessage(tr("Removed %1 from the library").arg(removed));
}

void LibraryShell::deleteSelected()
{
    // SH-DELETE: Delete Files. Nothing is selected: nothing is asked and nothing is said.
    const QList<qint64> ids = d->page->selectedTrackIds();
    if (ids.isEmpty())
        return;
    // The tracks' paths, in the order shown. Nothing on disk or in the library is touched until
    // the question is answered.
    QStringList paths;
    QHash<QString, qint64> idOfPath; // clean absolute path, as moveFilesToTrash gives it back
    QHash<qint64, QString> pathOfId; // the path as the library held it
    for (const qint64 id : ids) {
        // L-READFAIL 3: a track that cannot be looked up is passed over by no one: nothing is
        // asked, no file is touched, and the status bar says why, each time.
        const auto look = d->library->readTrack(id);
        if (look.failed()) {
            showMessage(tr("Could not delete files: the library could not be read"));
            return;
        }
        const std::optional<LibraryTrack> &track = look.value();
        if (!track)
            continue;
        paths.append(track->path);
        pathOfId.insert(id, track->path);
        idOfPath.insert(QDir::cleanPath(QFileInfo(track->path).absoluteFilePath()), id);
    }
    if (paths.isEmpty())
        return;

    // Step 1: the question. No is the default of the dialog, and ends the command: no file,
    // no track, no message, and the selection stays as it was.
    const QString question = paths.size() == 1
        ? tr("Move 1 file to the trash?")
        : tr("Move %1 files to the trash?").arg(paths.size());
    const bool yes = d->hooks.confirm
        ? d->hooks.confirm(question)
        : QMessageBox::question(d->window, tr("Delete Files"), question,
              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes;
    if (!yes)
        return;

    // Steps 2 and 3: to the trash, or the file stays. Only the tracks whose files went leave the
    // library's lists, in one call, and their rows are kept (SH-DELETE step 3). No file is removed
    // in any other way.
    int notThere = 0;
    int couldNot = 0; // refused and failed together
    QString whyNot; // the reason of the last of them
    QList<qint64> gone;
    // FD-TIDY: the trashes are tidied first; the line says what was done and found.
    const TrashTidy tidy = tidyTrashesFor(paths);
    for (const TrashOutcome &outcome : moveFilesToTrash(paths)) {
        switch (outcome.status) {
        case TrashOutcome::Status::Trashed:
            if (idOfPath.contains(outcome.path))
                gone.append(idOfPath.value(outcome.path));
            break;
        case TrashOutcome::Status::NotThere:
            ++notThere;
            break;
        case TrashOutcome::Status::Refused:
        case TrashOutcome::Status::Failed:
            ++couldNot;
            whyNot = outcome.reason;
            break;
        }
    }
    bool refused = false; // SH-FAILED: the library did not take the removal
    if (!gone.isEmpty()) {
        const QMetaObject::Connection listening
            = connect(d->library, &Library::failed, this, [&refused] { refused = true; });
        // SH-DELETE step 3: the time is the shell's `now`, or the clock without one.
        const QDateTime when = d->hooks.now ? d->hooks.now() : QDateTime::currentDateTimeUtc();
        d->library->markDeleted(gone, when);
        disconnect(listening);
        // Step 5: once, after the library was told: the paths as the library held them, in the
        // order shown.
        const QSet<qint64> wentIds(gone.cbegin(), gone.cend());
        QStringList wentPaths;
        for (const qint64 id : ids) {
            if (wentIds.contains(id) && pathOfId.contains(id))
                wentPaths.append(pathOfId.value(id));
        }
        emit filesTrashed(wentPaths);
    }

    // Step 4: the message.
    QString text;
    if (gone.isEmpty())
        text = tr("No file was moved to the trash");
    else if (gone.size() == 1)
        text = tr("Moved 1 file to the trash");
    else
        text = tr("Moved %1 files to the trash").arg(gone.size());
    // SH-DELETE step 4: the files are in the trash all the same, and the library still lists them.
    if (refused)
        text += gone.size() == 1 ? tr("; the library could not be changed and still lists it")
                                 : tr("; the library could not be changed and still lists them");
    if (notThere == 1)
        text += tr("; 1 was not there");
    else if (notThere > 1)
        text += tr("; %1 were not there").arg(notThere);
    if (couldNot == 1 && !whyNot.isEmpty())
        text += tr("; 1 could not be moved: %1").arg(whyNot); // SH-DELETE step 4, FD-NAMES
    else if (couldNot > 0)
        text += tr("; %1 could not be moved").arg(couldNot);
    // SH-DELETE step 4, FD-TIDY: what the tidy of the trash did and found.
    if (tidy.removedRecords == 1)
        text += tr("; removed 1 trash record with no file");
    else if (tidy.removedRecords > 1)
        text += tr("; removed %1 trash records with no file").arg(tidy.removedRecords);
    if (tidy.removedSpares.size() == 1)
        text += tr("; removed 1 half-made trash record linuxBee had left");
    else if (tidy.removedSpares.size() > 1)
        text += tr("; removed %1 half-made trash records linuxBee had left")
                    .arg(tidy.removedSpares.size());
    const qsizetype unusable = tidy.noRecord.size() + tidy.emptyRecord.size();
    if (unusable == 1)
        text += tr("; the trash holds 1 file with no usable record");
    else if (unusable > 1)
        text += tr("; the trash holds %1 files with no usable record").arg(unusable);
    showMessage(text);
}

void LibraryShell::sendToSection(const QString &section)
{
    // SH-COMMANDS: Send To puts the selected tracks in the section.
    const QList<qint64> ids = d->page->selectedTrackIds();
    if (ids.isEmpty())
        return;
    bool refused = false; // SH-FAILED
    const QMetaObject::Connection listening
        = connect(d->library, &Library::failed, this, [&refused] { refused = true; });
    const int moved = d->library->setCategory(ids, section);
    disconnect(listening);
    if (refused) {
        showMessage(tr("The library could not be changed: nothing was moved to %1").arg(section));
        return;
    }
    showMessage(tr("Moved %1 to %2").arg(moved).arg(section));
}

void LibraryShell::refreshAll()
{
    // SH-COMMANDS: view.refresh reads counts, playlists and the node's
    // tracks again. The search text is the user's; it stays.
    refreshCounts();
    d->navigator->setPlaylists(playlistIds());
    d->switchOrder(); // SH-NODE: view.refresh shows the node's own order again
    showNode();
}

}
