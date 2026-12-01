// LOCKED ACCEPTANCE TEST (the scan line says what half-made files it removed, and a refused
// storing still says what the scan moved; fix-h2a1). Written by the reviewer, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values are rules in docs/spec/library-shell.md (SH-MESSAGE) and library.md
// (L-LEFTOVERS, L-SETASIDE). The library, the music and the settings are this test's own, in a
// temporary folder.
#include <QAction>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "shell/scanrunner.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

bool put(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

struct Rig {
    QTemporaryDir dir;
    QString file;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> shell;
    QStringList folders;

    Rig()
        : file(dir.path() + QStringLiteral("/library.db"))
        , library(Library::open(file))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"),
                dir.path() + QStringLiteral("/music/a.flac")))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        folders = { dir.path() + QStringLiteral("/music") };
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.chooseFolders = [this] { return folders; };
        shell = std::make_unique<LibraryShell>(
            &window, &actions, library.get(), &playlists, &settings, hooks);
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    void scan()
    {
        if (QAction *action = actions.action(QStringLiteral("file.scanFolders")))
            action->trigger();
        else
            QTest::qFail("no such action", __FILE__, __LINE__);
    }
    // The database refuses every new track from now on: a trigger planted by a second connection.
    bool refuseNewTracks()
    {
        bool planted = false;
        {
            QSqlDatabase db
                = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("t"));
            db.setDatabaseName(file);
            if (db.open()) {
                QSqlQuery query(db);
                planted = query.exec(
                    QStringLiteral("CREATE TRIGGER refuse_one BEFORE INSERT ON tracks BEGIN SELECT "
                                   "RAISE(ABORT, 'refused for the test'); END"));
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(QStringLiteral("t"));
        return planted;
    }
};

}

class LibraryShellScanLeftoversTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void oneRemovedIsSaid();
    void twoRemovedAreCounted();
    void aRefusedStoringStillSaysWhatMoved();
};

void LibraryShellScanLeftoversTest::initTestCase()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
}

void LibraryShellScanLeftoversTest::oneRemovedIsSaid()
{
    // SH-MESSAGE, L-LEFTOVERS: "Scan Folders" removes a half-made file linuxBee left, and says so.
    Rig r;
    const QString leftover = r.folders.first() + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    QSignalSpy finished(r.shell->scanner(), &ScanRunner::finished);
    r.scan();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QTRY_VERIFY(!r.shell->scanner()->isRunning());
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; removed 1 half-made "
                       "file linuxBee had left"));
    QVERIFY(!QFileInfo::exists(leftover));
}

void LibraryShellScanLeftoversTest::twoRemovedAreCounted()
{
    Rig r;
    QVERIFY(put(r.folders.first() + QStringLiteral("/.lbsave-abc123-a.flac"), "half"));
    QVERIFY(put(r.folders.first() + QStringLiteral("/.lbmove-abc123"), "half"));
    QSignalSpy finished(r.shell->scanner(), &ScanRunner::finished);
    r.scan();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QTRY_VERIFY(!r.shell->scanner()->isRunning());
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; removed 2 half-made "
                       "files linuxBee had left"));
}

void LibraryShellScanLeftoversTest::aRefusedStoringStillSaysWhatMoved()
{
    // L-SETASIDE, N4 of H1's review: the files have moved before the storing, so a refused
    // storing still says what was put back and removed, then that the library could not be
    // changed.
    Rig r;
    const QString waiting = r.made(QStringLiteral("music/.linuxbee-replaced-1"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"),
        waiting + QStringLiteral("/old.mp3")));
    QVERIFY(put(r.folders.first() + QStringLiteral("/.lbpart-abc123-x.mp3"), "half"));
    QVERIFY(r.refuseNewTracks());
    QSignalSpy finished(r.shell->scanner(), &ScanRunner::finished);
    r.scan();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QTRY_VERIFY(!r.shell->scanner()->isRunning());
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 0 added, 0 updated, 0 missing, 0 not audio; put back ")
            + r.folders.first()
            + QStringLiteral("/old.mp3, which Organise had set aside; removed 1 half-made file "
                             "linuxBee had left; the library could not be changed, and what was "
                             "not stored will be found by the next scan"));
    QVERIFY(QFileInfo::exists(r.folders.first() + QStringLiteral("/old.mp3")));
}

QTEST_MAIN(LibraryShellScanLeftoversTest)
#include "tst_ui_libraryshell_scan_leftovers.moc"
