#include "shell/toolsshell.h"

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "shell/libraryshell.h"
#include "convert/convertdialog.h"
#include "organise/organisedialog.h"
#include "preferences/hotkeyspage.h"
#include "preferences/preferencesdialog.h"
#include "tageditor/tageditordialog.h"
#include "tagtools/capitalisepanel.h"
#include "tagtools/inferpanel.h"
#include "tagtools/removetagspanel.h"
#include "tagtools/renumberpanel.h"
#include "tagtools/searchreplacepanel.h"
#include "tagtools/tagtooldialog.h"
#include "tagundo/tagundo.h"
#include "tags/tagreader.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QSettings>
#include <QStandardPaths>
#include <QSet>
#include <QStatusBar>

#include <QDateTime>

#include <cstdlib>
#include <memory>
#include <optional>

#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

namespace linuxbee::ui {

// The state and the six commands. The helpers live here, not in the header, which
// is fixed by the seed.
struct ToolsShell::Private {
    MainWindow *window = nullptr;
    ActionRegistry *actions = nullptr;
    Library *library = nullptr;
    LibraryShell *libraryShell = nullptr;
    QSettings *settings = nullptr;
    Presenter presenter;
    QList<PageFactory> pageFactories;
    QString message;
    ToolsShell *owner = nullptr; // the context of the dialogs' connections

    // TS-UNDO, the run folder: this shell's folder under the cache folder, `run-` and six
    // characters, with the lock it holds while it lives. When the shell goes, the lock is
    // let go and the folder removed with what is in it. Nothing else is ever removed here.
    struct RunFolder {
        QString root;
        QString path; // empty when no folder could be made
        std::unique_ptr<QLockFile> lock;

        // TS-UNDO, covers kept: the .picture files of a folder's `pictures`. A link is not
        // looked through, and a link is not a picture.
        static int picturesIn(const QString &folder)
        {
            const QFileInfo pictures(folder + QStringLiteral("/pictures"));
            if (pictures.isSymLink() || !pictures.isDir())
                return 0;
            return int(QDir(pictures.absoluteFilePath())
                    .entryList({ QStringLiteral("*.picture") },
                        QDir::Files | QDir::Hidden | QDir::NoSymLinks)
                    .size());
        }

        // TS-UNDO: the folders of dead runs go, except one that holds covers, which is kept; a
        // held one, and any other name, stay. A link is removed itself and never followed
        // (isSymLink before isDir).
        static void tidy(const QString &root)
        {
            const QString started
                = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
            const QDir dir(root);
            const QFileInfoList entries = dir.entryInfoList({ QStringLiteral("run-*") },
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            for (const QFileInfo &entry : entries) {
                if (!entry.fileName().startsWith(QLatin1String("run-")))
                    continue;
                if (entry.isSymLink() || !entry.isDir()) {
                    QFile::remove(entry.absoluteFilePath());
                    continue;
                }
                // Judged by the holder being alive, never by the age of the file.
                QLockFile held(entry.absoluteFilePath() + QStringLiteral("/lock"));
                held.setStaleLockTime(0);
                if (!held.tryLock(0))
                    continue;
                held.unlock();
                if (picturesIn(entry.absoluteFilePath()) > 0) {
                    // Renamed, never over a name that is there. When that fails, the folder is
                    // left as it is and the next start tries again.
                    const QString target = root + QStringLiteral("/kept-") + started
                        + QLatin1Char('-') + entry.fileName().mid(4, 6);
                    renameat2(AT_FDCWD, QFile::encodeName(entry.absoluteFilePath()).constData(),
                        AT_FDCWD, QFile::encodeName(target).constData(), RENAME_NOREPLACE);
                    continue;
                }
                QDir(entry.absoluteFilePath()).removeRecursively();
            }
        }

        // TS-UNDO, covers kept: what the `kept-` folders of the root hold, said as TS-MESSAGE has
        // it; nothing when they hold no picture. The root is not looked through when it is a link,
        // and a `kept-` entry that is a link is not a folder of ours.
        static QString keptSaid(const QString &root)
        {
            if (QFileInfo(root).isSymLink())
                return QString();
            const QFileInfoList entries = QDir(root).entryInfoList({ QStringLiteral("kept-*") },
                QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden, QDir::Name);
            int pictures = 0;
            int folders = 0;
            QString name;
            for (const QFileInfo &entry : entries) {
                const int here = picturesIn(entry.absoluteFilePath());
                if (here == 0)
                    continue;
                pictures += here;
                ++folders;
                name = entry.fileName();
            }
            if (folders == 0)
                return QString();
            const QString where = QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", ", in linuxbee/undo under the cache folder");
            if (folders > 1)
                return QCoreApplication::translate("linuxbee::ui::ToolsShell",
                           "%1 pictures undos held when linuxBee was stopped are kept in %2 "
                           "folders kept-\u2026")
                           .arg(pictures)
                           .arg(folders)
                    + where;
            if (pictures == 1)
                return QCoreApplication::translate("linuxbee::ui::ToolsShell",
                           "1 picture an undo held when linuxBee was stopped is kept in %1")
                           .arg(name)
                    + where;
            return QCoreApplication::translate("linuxbee::ui::ToolsShell",
                       "%1 pictures an undo held when linuxBee was stopped are kept in %2")
                       .arg(pictures)
                       .arg(name)
                + where;
        }

        RunFolder()
            : root(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
                  + QStringLiteral("/linuxbee/undo"))
        {
            // The last name of the root must be a folder, not a link; judged before and
            // after it is made. Folders above it may be links.
            if (QFileInfo(root).isSymLink() || !QDir().mkpath(root) || QFileInfo(root).isSymLink())
                return;
            // One start at a time: tidying and making the folder happen under this lock,
            // let go on every way out (it goes out of scope with the constructor).
            QLockFile start(root + QStringLiteral("/start.lock"));
            start.setStaleLockTime(0);
            if (!start.tryLock(2000))
                return;
            tidy(root);
            // mkdtemp makes the folder with mode 0700 at once.
            QByteArray name = QFile::encodeName(root + QStringLiteral("/run-XXXXXX"));
            if (!mkdtemp(name.data()))
                return;
            const QString made = QFile::decodeName(name);
            // TS-UNDO: the root is forced, so the run folder's name is on the disk before a
            // cover is kept in it. A root that cannot be forced is a run folder not made.
            const int rootFd
                = ::open(QFile::encodeName(root).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            const bool forced = rootFd >= 0 && undoIo().fsync(rootFd) == 0;
            if (rootFd >= 0)
                ::close(rootFd);
            if (!forced) {
                QDir(made).removeRecursively();
                return;
            }
            auto held = std::make_unique<QLockFile>(made + QStringLiteral("/lock"));
            held->setStaleLockTime(0);
            if (!held->tryLock(0)) {
                QDir(made).removeRecursively();
                return;
            }
            lock = std::move(held);
            path = made;
        }

        ~RunFolder()
        {
            if (path.isEmpty())
                return;
            lock->unlock();
            lock.reset();
            QDir(path).removeRecursively();
        }

        // Where the undo keeps pictures. With no folder, an empty text: the undo then keeps
        // no picture at all, and no stand-in path is used.
        QString pictures() const
        {
            return path.isEmpty() ? QString() : path + QStringLiteral("/pictures");
        }

        // Where the undo lists what it keeps (UN-RECORD step 5): beside `pictures`, never in it.
        // With no folder, an empty text: no list.
        QString list() const
        {
            return path.isEmpty() ? QString() : path + QStringLiteral("/kept.jsonl");
        }
    };

    // The folder is declared before the undo: members go in reverse order, so the undo
    // removes its files first, then the lock is let go, then the folder is removed.
    RunFolder house;
    std::unique_ptr<TagUndo> undo;
    bool changeOpen = false; // between begin and end of a dialog the shell presented

    // TS-UNDO: begin(the dialog's title) before the presenter, end() after it, however
    // the presenter is left.
    struct Step {
        Private *p;
        Step(Private *owner, const QString &name)
            : p(owner)
        {
            p->changeOpen = true;
            p->notKeptNames.clear(); // a dialog closed without a message tells nothing later
            p->notKeptFiles = 0;
            p->refused.clear(); // TS-STALE: counted for this dialog only
            p->refusedSaid = 0;
            p->savedCount = 0;
            p->undo->begin(name);
        }
        ~Step()
        {
            p->undo->end();
            p->changeOpen = false;
        }
        Step(const Step &) = delete;
        Step &operator=(const Step &) = delete;
    };

    // TS-TAGS, not kept: what the saves since the last message could not keep in ID3v2.3,
    // the names once each and the number of files that had any. Told once, then forgotten.
    QSet<QString> notKeptNames;
    int notKeptFiles = 0;

    // TS-STALE: the fields the library held for each path the dialog was given, the id it
    // is held under, and what this dialog's saves refused because the file had changed.
    struct Held {
        qint64 id = 0;
        QMap<QString, QStringList> fields;
    };
    QHash<QString, Held> held;
    QList<qint64> refused; // ids, each once, in the order refused
    int refusedSaid = 0; // how many of `refused` the last message named
    int savedCount = 0; // tracks saved by this dialog so far

    TagUndo::Writer saver()
    {
        return [this](const QString &path, const TagChanges &changes) {
            // TS-STALE: just before the write, the file's tags are read again. A file that is not
            // there, or not audio, is left to the writer to answer.
            const auto was = held.constFind(path);
            if (was != held.cend()) {
                const ReadResult now = readTags(path, ReadOptions { false, false });
                if (now.status == ReadResult::Status::Ok && now.tags.fields != was->fields) {
                    if (!refused.contains(was->id))
                        refused.append(was->id);
                    WriteResult changed;
                    changed.status = WriteResult::Status::ChangedOnDisk;
                    changed.problems.append(QCoreApplication::translate(
                        "linuxbee::ui::ToolsShell", "changed on disk since the library read it"));
                    return changed;
                }
            }
            // W-ID3V1-PREF: read at each save, so a change applied with the window open holds for
            // the next one. On unless the stored text is false or 0; missing is on.
            const QString id3v1 = settings
                ? settings->value(QStringLiteral("tags/writeId3v1")).toString().toLower()
                : QString();
            undo->setWriteId3v1(
                !(id3v1 == QStringLiteral("false") || id3v1 == QStringLiteral("0")));
            const WriteResult result = undo->write(path, changes);
            if (result.status == WriteResult::Status::Ok && !result.notKept.isEmpty()) {
                ++notKeptFiles;
                for (const QString &line : result.notKept) {
                    const qsizetype colon = line.indexOf(QStringLiteral(": "));
                    notKeptNames.insert(colon < 0 ? line : line.left(colon));
                }
            }
            return result;
        };
    }

    // TS-STALE: the files refused read again, and the words about them. Empty when none was
    // refused. `someSaved` picks the form that follows "Saved tags of N tracks".
    QString takeRefused(bool someSaved)
    {
        for (const qint64 id : std::as_const(refused))
            library->refresh(id);
        refusedSaid = int(refused.size());
        if (refused.isEmpty())
            return QString();
        if (someSaved)
            return refused.size() == 1
                ? QCoreApplication::translate("linuxbee::ui::ToolsShell",
                      "; 1 file not saved: it changed on disk since the library read it")
                : QCoreApplication::translate("linuxbee::ui::ToolsShell",
                      "; %1 files not saved: they changed on disk since the library read them")
                      .arg(refused.size());
        return refused.size() == 1
            ? QCoreApplication::translate("linuxbee::ui::ToolsShell",
                  "No tags were saved: 1 file changed on disk since the library read it")
            : QCoreApplication::translate("linuxbee::ui::ToolsShell",
                  "No tags were saved: %1 files changed on disk since the library read them")
                  .arg(refused.size());
    }

    // TS-STALE: after the dialog, a refusal no message has named yet (nothing was saved after it).
    void sayRefused()
    {
        if (refused.size() <= refusedSaid)
            return;
        if (savedCount > 0)
            showMessage(savedText(savedCount) + takeRefused(true) + takeNotKept());
        else
            showMessage(takeRefused(false) + takeNotKept());
    }

    static QString savedText(qsizetype count)
    {
        return count == 1
            ? QCoreApplication::translate("linuxbee::ui::ToolsShell", "Saved tags of 1 track")
            : QCoreApplication::translate("linuxbee::ui::ToolsShell", "Saved tags of %1 tracks")
                  .arg(count);
    }

    // The text that goes on a save message, empty when nothing was lost; forgets it.
    QString takeNotKept()
    {
        QString text;
        if (notKeptFiles > 0) {
            QStringList names(notKeptNames.cbegin(), notKeptNames.cend());
            names.sort();
            text = QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "; not kept in ID3v2.3: %1 (%2)")
                       .arg(names.join(QStringLiteral(", ")),
                           notKeptFiles == 1
                               ? QCoreApplication::translate("linuxbee::ui::ToolsShell", "1 file")
                               : QCoreApplication::translate("linuxbee::ui::ToolsShell", "%1 files")
                                     .arg(notKeptFiles));
        }
        notKeptNames.clear();
        notKeptFiles = 0;
        return text;
    }

    // TS-MESSAGE: one line in the window's status bar, kept as lastMessage().
    void showMessage(const QString &text)
    {
        message = text;
        window->statusBar()->showMessage(text);
    }

    // TS-SELECTION: the selected tracks in the order shown. With none, the message
    // says so and the list is empty.
    QList<qint64> selectedIds()
    {
        QList<qint64> ids = libraryShell->selectedTrackIds();
        if (ids.isEmpty())
            showMessage(QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "Select one or more tracks first"));
        return ids;
    }

    // TS-TAGS: one target per selected track, with the tags the library holds for it.
    // The tagging tools are given the same targets (TS-TOOLS).
    // L-READFAIL 3: a track that cannot be looked up is not passed over: nothing is given, the
    // status bar says why, and the caller opens nothing.
    std::optional<QList<EditTarget>> targetsFor(const QList<qint64> &ids)
    {
        QList<EditTarget> targets;
        held.clear();
        for (const qint64 id : ids) {
            const auto look = library->readTrack(id);
            if (look.failed()) {
                showMessage(QCoreApplication::translate("linuxbee::ui::ToolsShell",
                    "Could not edit the tags: the library could not be read"));
                return std::nullopt;
            }
            const std::optional<LibraryTrack> &track = look.value();
            if (!track)
                continue;
            EditTarget target;
            target.id = track->id;
            target.path = track->path;
            target.tags = track->tags;
            held.insert(target.path, Held { target.id, track->tags.fields });
            // TS-TOOLS, Pictures: the library keeps only a count, so each picture
            // becomes an entry without data, as a read without picture data gives.
            for (int i = 0; i < track->pictureCount; ++i)
                target.tags.pictures.append(Picture());
            targets.append(target);
        }
        return targets;
    }

    void editTags()
    {
        const QList<qint64> ids = selectedIds();
        if (ids.isEmpty())
            return;
        const std::optional<QList<EditTarget>> targets = targetsFor(ids);
        if (!targets)
            return;
        TagEditorDialog dialog(*targets, window);
        dialog.setSaver(saver());
        QObject::connect(&dialog, &TagEditorDialog::saved, owner,
            [this](const QList<qint64> &saved) { tagsSaved(saved); });
        const Step step(this, dialog.windowTitle());
        presenter(&dialog);
        sayRefused();
    }

    // TS-TAGS: the files written are read again by the library, then the window is told.
    void tagsSaved(const QList<qint64> &saved)
    {
        if (saved.isEmpty())
            return;
        savedCount += int(saved.size());
        for (const qint64 id : saved) {
            library->refresh(id);
            // TS-STALE: what the library holds now is what a later save in this dialog is checked
            // against; a refused file keeps the old fields, so it stays refused.
            for (auto it = held.begin(); it != held.end(); ++it) {
                if (it->id != id)
                    continue;
                const auto look = library->readTrack(id);
                if (!look.failed() && look.value())
                    it->fields = look.value()->tags.fields;
            }
        }
        showMessage(savedText(saved.size()) + takeRefused(true) + takeNotKept());
    }

    // TS-TOOLS: the tagging-tool dialog with the panel, on the selected tracks, with the
    // shell's settings so that the options are remembered. The dialog takes the panel
    // as its child.
    void tagTool(ToolPanel *panel, const QList<qint64> &ids)
    {
        const std::optional<QList<EditTarget>> targets = targetsFor(ids);
        if (!targets) {
            delete panel; // the dialog would have taken it as its child
            return;
        }
        TagToolDialog dialog(panel, *targets, settings, window);
        dialog.setSaver(saver());
        QObject::connect(&dialog, &TagToolDialog::saved, owner,
            [this](const QList<qint64> &saved) { tagsSaved(saved); });
        const Step step(this, dialog.windowTitle());
        presenter(&dialog);
        sayRefused();
    }

    // TS-TOOLS, TS-SELECTION: with nothing selected the message is given and no panel is made.
    void searchReplace()
    {
        const QList<qint64> ids = selectedIds();
        if (!ids.isEmpty())
            tagTool(new SearchReplacePanel(), ids);
    }

    void capitalise()
    {
        const QList<qint64> ids = selectedIds();
        if (!ids.isEmpty())
            tagTool(new CapitalisePanel(), ids);
    }

    void removeTags()
    {
        const QList<qint64> ids = selectedIds();
        if (!ids.isEmpty())
            tagTool(new RemoveTagsPanel(), ids);
    }

    void renumber()
    {
        const QList<qint64> ids = selectedIds();
        if (!ids.isEmpty())
            tagTool(new RenumberPanel(), ids);
    }

    void inferFromFilename()
    {
        const QList<qint64> ids = selectedIds();
        if (!ids.isEmpty())
            tagTool(new InferPanel(), ids);
    }

    // TS-UNDO: asks nothing. With no step, says so. Otherwise puts the step back, has the
    // library read each restored file it knows once, and says how many went and how many not.
    void undoLast()
    {
        if (changeOpen) {
            showMessage(QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "Undo is not available while a change is being made"));
            return;
        }
        if (!undo->canUndo()) {
            showMessage(QCoreApplication::translate("linuxbee::ui::ToolsShell", "Nothing to undo"));
            return;
        }
        const QString name = undo->name();
        const TagUndo::Outcome outcome = undo->undo();
        // L-READFAIL 3: the files are back already, so Undo cannot be refused. It stops refreshing
        // at the first look the library cannot make, and says the library was not brought up to
        // date.
        bool unread = false;
        for (const QString &path : outcome.restored) {
            const auto look = library->readTrackByPath(path);
            if (look.failed()) {
                unread = true;
                break;
            }
            if (const std::optional<LibraryTrack> &track = look.value())
                library->refresh(track->id);
        }
        const qsizetype put = outcome.restored.size();
        QString text = put == 1
            ? QCoreApplication::translate("linuxbee::ui::ToolsShell", "Undid %1: 1 file put back")
                  .arg(name)
            : QCoreApplication::translate("linuxbee::ui::ToolsShell", "Undid %1: %2 files put back")
                  .arg(name)
                  .arg(put);
        if (unread)
            text += QCoreApplication::translate("linuxbee::ui::ToolsShell",
                "; the library could not be read, so it shows the old tags until it can");
        // UN-SAME: files that are no longer the file that was edited were left as they are.
        if (outcome.changed.size() == 1)
            text += QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "; 1 changed or moved since, and left as it is");
        else if (!outcome.changed.isEmpty())
            text += QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "; %1 changed or moved since, and left as they are")
                        .arg(outcome.changed.size());
        if (!outcome.failed.isEmpty())
            text += QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", "; %1 could not be put back (Undo tries again)")
                        .arg(outcome.failed.size());
        // LOCK-WHOLE: the first failed file, in the order of `failed`, whose write gave words.
        for (const QString &path : outcome.failed) {
            const auto why = outcome.reasons.constFind(path);
            if (why == outcome.reasons.constEnd())
                continue;
            text += QCoreApplication::translate("linuxbee::ui::ToolsShell", ": %1 (%2)")
                        .arg(QFileInfo(path).fileName(), why.value());
            break;
        }
        // UN-SAME: with nothing failed, the files changed since are all that is left, and trying
        // again will not put them back.
        if (outcome.failed.isEmpty() && !outcome.changed.isEmpty())
            text += QCoreApplication::translate(
                "linuxbee::ui::ToolsShell", " (a new edit drops this)");
        showMessage(text);
    }

    // TS-ORGANISE: the organiser is given the selected paths and the settings.
    void organise()
    {
        if (selectedIds().isEmpty())
            return;
        OrganiseDialog dialog(libraryShell->selectedPaths(), settings, window);
        QObject::connect(&dialog, &OrganiseDialog::organised, owner,
            [this](const OrganiseReport &report) { organisedFiles(report); });
        presenter(&dialog);
    }

    // TS-ORGANISE: a file that was moved keeps its library track, now at the new place. The
    // moved outcomes go, in the report's order, to one recordMoves, which does to the tracks
    // what was done to the files; the playlists and the queue are brought up to date once for
    // the run (TS-ORGANISE, L-MOVED). The shell looks at nothing else.
    void organisedFiles(const OrganiseReport &report)
    {
        QList<FileMove> moves;
        for (const MoveOutcome &outcome : report.outcomes) {
            if (outcome.status == MoveOutcome::Status::Done && outcome.moved
                && outcome.target != outcome.source)
                moves.append({ outcome.source, outcome.target });
        }
        // TS-ORGANISE: the library saying `failed` during this one call, and only then, ends the
        // line with what the user needs to know.
        bool refused = false;
        // TS-ORGANISE: the last sentence the status bar was given during this call. The library
        // shell says the playlists' sentence then, and this line would replace it at once.
        QString playlistsSaid;
        if (!moves.isEmpty()) {
            const QMetaObject::Connection listening = QObject::connect(
                library, &Library::failed, owner, [&refused] { refused = true; });
            const QMetaObject::Connection saying = QObject::connect(window->statusBar(),
                &QStatusBar::messageChanged, owner, [&playlistsSaid](const QString &text) {
                    if (!text.isEmpty())
                        playlistsSaid = text;
                });
            library->recordMoves(moves);
            QObject::disconnect(saying);
            QObject::disconnect(listening);
        }
        QString line = QCoreApplication::translate(
            "linuxbee::ui::ToolsShell", "Organised: %1 done, %2 skipped, %3 failed")
                           .arg(report.done)
                           .arg(report.skipped)
                           .arg(report.failed);
        if (refused)
            line += QCoreApplication::translate("linuxbee::ui::ToolsShell",
                "; the library could not be changed and still lists the files where they were");
        else if (!playlistsSaid.isEmpty())
            line += QStringLiteral("; ") + playlistsSaid;
        showMessage(line);
    }

    // TS-CONVERT: the converter is given the selected paths and the settings.
    void convert()
    {
        if (selectedIds().isEmpty())
            return;
        ConvertDialog dialog(libraryShell->selectedPaths(), settings, window);
        QObject::connect(&dialog, &ConvertDialog::converted, owner,
            [this](const QStringList &paths) { convertedFiles(paths); });
        presenter(&dialog);
    }

    // TS-CONVERT: the results are not added to the library. A run that reports no
    // results gives no message; the spec is silent on that case.
    void convertedFiles(const QStringList &paths)
    {
        if (paths.isEmpty())
            return;
        const QString text = paths.size() == 1
            ? QCoreApplication::translate("linuxbee::ui::ToolsShell", "Converted 1 file")
            : QCoreApplication::translate("linuxbee::ui::ToolsShell", "Converted %1 files")
                  .arg(paths.size());
        showMessage(text);
    }

    // TS-PREFERENCES: needs no selection. The dialog is built as the command builds it
    // and handed to the presenter.
    void preferences()
    {
        PreferencesDialog dialog(window);
        fillPreferences(&dialog);
        presenter(&dialog);
    }

    // TS-PREFERENCES: the Hotkeys page first, then the page of each factory in the order
    // added. A factory that gives no page adds nothing. The dialog owns each page.
    void fillPreferences(PreferencesDialog *dialog)
    {
        dialog->addPage(new HotkeysPage(actions, settings));
        for (const PageFactory &factory : pageFactories) {
            if (PreferencesPage *page = factory())
                dialog->addPage(page);
        }
    }
};

ToolsShell::ToolsShell(MainWindow *window, ActionRegistry *actions, Library *library,
    LibraryShell *libraryShell, QSettings *settings, Presenter presenter, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->owner = this;
    d->window = window;
    d->actions = actions;
    d->library = library;
    d->libraryShell = libraryShell;
    d->settings = settings;
    d->undo = std::make_unique<TagUndo>(d->house.pictures());
    d->undo->setList(d->house.list());
    // TS-UNDO, covers kept: the first message, after the tidy, says what was kept and is still.
    const QString kept = Private::RunFolder::keptSaid(d->house.root);
    if (!kept.isEmpty())
        d->showMessage(kept);
    // TS-UNDO, UN-MOVED: the undo is told of every move the library reports, so a change is
    // undone in the file where the move has put it. The undo dies with the shell, so the
    // connection ends with it.
    TagUndo *const undo = d->undo.get();
    connect(library, &Library::pathsMoved, undo,
        [undo](const QHash<QString, QString> &oldToNew) { undo->moved(oldToNew); });
    d->presenter
        = presenter ? std::move(presenter) : Presenter([](QDialog *dialog) { dialog->exec(); });

    // TS-COMMANDS: the shell is the context of its commands, so destroying the shell
    // frees them and the ids are free again.
    d->actions->implement(QStringLiteral("file.editTags"), this, [this] { d->editTags(); });
    d->actions->implement(QStringLiteral("edit.undo"), this, [this] { d->undoLast(); });
    d->actions->implement(QStringLiteral("file.organise"), this, [this] { d->organise(); });
    d->actions->implement(QStringLiteral("tools.convert"), this, [this] { d->convert(); });
    d->actions->implement(QStringLiteral("edit.preferences"), this, [this] { d->preferences(); });
    d->actions->implement(
        QStringLiteral("tools.tagging.searchReplace"), this, [this] { d->searchReplace(); });
    d->actions->implement(
        QStringLiteral("tools.tagging.capitalise"), this, [this] { d->capitalise(); });
    d->actions->implement(
        QStringLiteral("tools.tagging.removeTags"), this, [this] { d->removeTags(); });
    d->actions->implement(
        QStringLiteral("tools.tagging.renumber"), this, [this] { d->renumber(); });
    d->actions->implement(QStringLiteral("tools.tagging.inferFromFilename"), this,
        [this] { d->inferFromFilename(); });
}

ToolsShell::~ToolsShell()
{
    delete d;
}

TagUndo *ToolsShell::tagUndo() const
{
    return d->undo.get();
}

void ToolsShell::addPreferencesPage(PageFactory factory)
{
    // TS-PREFERENCES: an empty factory adds nothing.
    if (factory)
        d->pageFactories.append(std::move(factory));
}

QStringList ToolsShell::preferencesPages() const
{
    // The titles only: the pages are built for this dialog, which is never shown, and
    // they die with it.
    PreferencesDialog dialog;
    d->fillPreferences(&dialog);
    return dialog.pages();
}

QString ToolsShell::lastMessage() const
{
    return d->message;
}

}
