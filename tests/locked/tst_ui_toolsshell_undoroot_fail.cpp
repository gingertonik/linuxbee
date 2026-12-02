// LOCKED ACCEPTANCE TEST (tools shell: a root that cannot be forced is a run folder that cannot be
// made). Written by the planner from the review of fix-undo-whole-a, not by the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tools-shell.md, TS-UNDO ("the run folder"): once the run folder is
// made, the root is forced; a root that cannot be forced is a run folder that cannot be made: it is
// removed, and the shell has none. The review (2026-12-01, R1 and R6) found that ignoring the
// failure, or leaving the unforced folder, passed every locked row; with the failure ignored a
// Remove Tags went on to change the music files. The forcing call goes through `undoIo().fsync`.
//
// Every case runs with a cache folder of its own and copies of fixtures.
#include <QtTest>

#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cerrno>
#include <unistd.h>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "shell/toolsshell.h"
#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;
using namespace linuxbee::ui;

class ToolsShellUndoRootFailTest : public QObject {
    Q_OBJECT
private slots:
    void aRootThatCannotBeForcedLeavesNoRunFolderAndNoCoverIsTaken();
};

void ToolsShellUndoRootFailTest::aRootThatCannotBeForcedLeavesNoRunFolderAndNoCoverIsTaken()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("XDG_CACHE_HOME", QFile::encodeName(dir.path() + QStringLiteral("/cache")));
    QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation), dir.path() + QStringLiteral("/cache"));
    const QString root = dir.path() + QStringLiteral("/cache/linuxbee/undo");
    QVERIFY(QDir().mkpath(root));
    QVERIFY(QDir().mkpath(dir.path() + QStringLiteral("/playlists")));
    const QString music = dir.path() + QStringLiteral("/b.m4a");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.m4a"), music));
    QFile::setPermissions(music, QFile::ReadOwner | QFile::WriteOwner);
    QCOMPARE(readTags(music).tags.pictures.size(), 1); // GEN: basic.m4a has one

    const QString rootCanon = QFileInfo(root).canonicalFilePath();
    const auto before = undoIo().fsync;
    undoIo().fsync = [rootCanon](int fd) {
        if (QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd))).canonicalFilePath() == rootCanon) {
            errno = EIO;
            return -1;
        }
        return ::fsync(fd);
    };
    {
        std::unique_ptr<Library> library(Library::open(QStringLiteral(":memory:")));
        PlaylistStore playlists(dir.path() + QStringLiteral("/playlists"));
        QSettings settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat);
        ActionRegistry actions;
        MainWindow window(&actions, &settings);
        LibraryShell lib(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        ToolsShell tools(&window, &actions, library.get(), &lib, &settings, [](QDialog *) { });

        // R6: the run folder that could not be forced is removed, not left.
        const QStringList runs = QDir(root).entryList({ QStringLiteral("run-*") }, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
        QCOMPARE(runs, QStringList());

        // R1: with no run folder no cover can be kept, so taking a cover out is refused and the
        // music file keeps it.
        if (TagUndo *undo = tools.tagUndo()) {
            TagChanges none;
            none.pictures = QList<Picture>();
            undo->begin(QStringLiteral("Remove Tags"));
            const WriteResult result = undo->write(music, none);
            undo->end();
            QCOMPARE(int(result.status), int(WriteResult::Status::Failed));
        }
        QCOMPARE(readTags(music).tags.pictures.size(), 1);
    }
    undoIo().fsync = before;
}

QTEST_MAIN(ToolsShellUndoRootFailTest)
#include "tst_ui_toolsshell_undoroot_fail.moc"
