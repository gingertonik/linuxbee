// LOCKED ACCEPTANCE TEST (FD-INTRASH through the window's Delete Files). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// A library can hold a file that sits in the trash (a folder scanned that a file manager later trashed
// into, or a library whose folder is the trash). Delete Files on it must leave the trash as it was, keep
// the track, and say why. Expected values: docs/spec/delete-files.md (FD-INTRASH) and
// docs/spec/library-shell.md (SH-DELETE's message). The trash is a folder of this test's own.
#include <QAction>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QStringList listing(const QString &root)
{
    QStringList out;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile f(path);
        const QByteArray sum = QFileInfo(path).isFile() && f.open(QIODevice::ReadOnly)
            ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex()
            : QByteArray("-");
        out.append(QDir(root).relativeFilePath(path) + QLatin1Char(' ') + QString::fromLatin1(sum));
    }
    out.sort();
    return out;
}

}

class TrashInTrashWindowTest : public QObject {
    Q_OBJECT
private slots:
    void deleteFilesOnATrackInTheTrash();
};

void TrashInTrashWindowTest::deleteFilesOnATrackInTheTrash()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath(QStringLiteral("xdg-data"))));
    const QString trash = dir.filePath(QStringLiteral("xdg-data/Trash"));
    QVERIFY(QDir().mkpath(trash + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(trash + QStringLiteral("/info")));
    const QString inside = trash + QStringLiteral("/files/a.flac");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), inside));
    {
        QFile record(trash + QStringLiteral("/info/a.flac.trashinfo"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write("[Trash Info]\nPath=/music/a.flac\nDeletionDate=2026-12-16T12:00:00\n");
    }
    QDir().mkpath(dir.filePath(QStringLiteral("music")));
    const QString outside = dir.filePath(QStringLiteral("music/b.flac"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), outside));

    const QDateTime now(QDate(2026, 12, 16), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<Library> library = Library::open(QStringLiteral(":memory:"));
    QVERIFY(library->addFile(inside, QStringLiteral("Music"), now) != 0);
    QVERIFY(library->addFile(outside, QStringLiteral("Music"), now) != 0);
    QDir().mkpath(dir.filePath(QStringLiteral("playlists")));
    PlaylistStore playlists(dir.filePath(QStringLiteral("playlists")));
    QSettings settings(dir.filePath(QStringLiteral("s.ini")), QSettings::IniFormat);
    ActionRegistry actions;
    MainWindow window(&actions, &settings);
    ShellHooks hooks;
    hooks.now = [now] { return now; };
    hooks.confirm = [](const QString &) { return true; };
    LibraryShell shell(&window, &actions, library.get(), &playlists, &settings, hooks);
    QVERIFY(actions.isImplemented(QStringLiteral("file.delete")));

    const QStringList before = listing(trash);
    shell.trackList()->selectTracks({ library->trackByPath(inside)->id });
    actions.action(QStringLiteral("file.delete"))->trigger();
    QCOMPARE(listing(trash), before);
    QVERIFY(library->trackByPath(inside).has_value());
    QCOMPARE(shell.lastMessage(),
        QStringLiteral("No file was moved to the trash; 1 could not be moved: it is in the trash already"));

    // With a file from outside the trash beside it, that one still goes.
    shell.trackList()->selectTracks({ library->trackByPath(inside)->id, library->trackByPath(outside)->id });
    actions.action(QStringLiteral("file.delete"))->trigger();
    QVERIFY(!QFile::exists(outside));
    QVERIFY(QFile::exists(inside));
    QVERIFY(library->trackByPath(inside).has_value());
    QVERIFY(!library->trackByPath(outside).has_value());
    QCOMPARE(shell.lastMessage(),
        QStringLiteral("Moved 1 file to the trash; 1 could not be moved: it is in the trash already"));
}

QTEST_MAIN(TrashInTrashWindowTest)
#include "tst_ui_trash_intrash.moc"
