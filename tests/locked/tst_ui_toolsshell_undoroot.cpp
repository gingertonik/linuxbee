// LOCKED ACCEPTANCE TEST (tools shell: the run folder's name is on the disk before the undo keeps a
// cover in it). Written by the planner, not the builder. The builder makes these pass by changing
// src/, never by editing this file. A test believed to be wrong is reported, with the reason, and
// left alone.
//
// Expected values: docs/spec/tools-shell.md, TS-UNDO ("the run folder"). The review of
// fix-undo-a5b (2026-12-01, item 2): the run folder is made with mkdtemp in `undo/`, and `undo/`
// was never forced, so a power cut could leave the kept covers with no name that leads to them.
// The forcing call goes through the seam `undoIo().fsync`, which this test watches.
//
// Every case runs with a cache folder of its own and copies of fixtures.
#include <QtTest>

#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <unistd.h>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "shell/toolsshell.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

// Each forced descriptor's canonical path, in order.
struct Watch {
    QStringList seen;
    std::function<int(int)> before;
    Watch()
    {
        before = undoIo().fsync;
        undoIo().fsync = [this](int fd) {
            seen.append(QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd))).canonicalFilePath());
            return ::fsync(fd);
        };
    }
    ~Watch() { undoIo().fsync = before; }
};

} // namespace

class ToolsShellUndoRootTest : public QObject {
    Q_OBJECT
private slots:
    void theRunFoldersNameIsForcedWhenItIsMade();
};

// TS-UNDO, the run folder: once it is made, the folder it is made in (`undo/`) is forced to the
// disk, before the shell can keep a cover in it.
void ToolsShellUndoRootTest::theRunFoldersNameIsForcedWhenItIsMade()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("XDG_CACHE_HOME", QFile::encodeName(dir.path() + QStringLiteral("/cache")));
    QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation), dir.path() + QStringLiteral("/cache"));
    const QString root = dir.path() + QStringLiteral("/cache/linuxbee/undo");
    QVERIFY(QDir().mkpath(dir.path() + QStringLiteral("/playlists")));

    Watch watch;
    std::unique_ptr<Library> library(Library::open(QStringLiteral(":memory:")));
    PlaylistStore playlists(dir.path() + QStringLiteral("/playlists"));
    QSettings settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat);
    ActionRegistry actions;
    MainWindow window(&actions, &settings);
    LibraryShell lib(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
    ToolsShell tools(&window, &actions, library.get(), &lib, &settings, [](QDialog *) { });
    QVERIFY(tools.tagUndo());

    const QStringList runs = QDir(root).entryList({ QStringLiteral("run-*") }, QDir::Dirs | QDir::NoDotAndDotDot);
    QCOMPARE(runs.size(), 1);
    QVERIFY2(watch.seen.contains(QFileInfo(root).canonicalFilePath()), qPrintable(watch.seen.join(QStringLiteral(" | "))));
}

QTEST_MAIN(ToolsShellUndoRootTest)
#include "tst_ui_toolsshell_undoroot.moc"
