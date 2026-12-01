// LOCKED ACCEPTANCE TEST (the window says what the scan could not check; a refused part keeps what
// the sweep did; fix-h2a2a). Written by the reviewer, not the builder. The builder makes these pass
// by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values are rules in docs/spec/library-shell.md (SH-MESSAGE), library.md (L-SETASIDE,
// L-LEFTOVERS) and scan-runner.md (SR-REFUSED). A disk without locks is played by the ScratchIo
// seam (tag-safe-save.md). The library, the music and the settings are this test's own.
#include <QAction>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>

#include <unistd.h>

#include "actions/actionregistry.h"
#include "files/names.h"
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

// The database refuses every new track from now on: a trigger planted by a second connection.
bool refuseNewTracks(const QString &file)
{
    bool planted = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("t"));
        db.setDatabaseName(file);
        if (db.open()) {
            QSqlQuery query(db);
            planted
                = query.exec(QStringLiteral("CREATE TRIGGER refuse_one BEFORE INSERT ON tracks "
                                            "BEGIN SELECT RAISE(ABORT, 'refused for the test'); "
                                            "END"));
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(QStringLiteral("t"));
    return planted;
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
};

}

class LibraryShellScanUncheckedTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aSetAsideNotCheckedIsSaid();
    void halfMadeFilesNotCheckedAreCounted();
    void aRefusedEarlierPartKeepsWhatTheSweepDid();
};

void LibraryShellScanUncheckedTest::initTestCase()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
}

void LibraryShellScanUncheckedTest::aSetAsideNotCheckedIsSaid()
{
    // SH-MESSAGE, L-SETASIDE: a set-aside file that cannot be opened (mode 000) is left and named.
    Rig r;
    const QString waiting = r.made(QStringLiteral("music/.linuxbee-replaced-1"));
    const QString old = waiting + QStringLiteral("/old.mp3");
    QVERIFY(put(old, "the old one"));
    QVERIFY(QFile::setPermissions(old, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(old).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 000 (root?)");
    QSignalSpy finished(r.shell->scanner(), &ScanRunner::finished);
    r.scan();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QTRY_VERIFY(!r.shell->scanner()->isRunning());
    QFile::setPermissions(old, QFile::ReadOwner | QFile::WriteOwner);
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; set aside by "
                       "Organise: 1 not checked")); // fix-h2a2d: counts only (SH-MESSAGE)
}

void LibraryShellScanUncheckedTest::halfMadeFilesNotCheckedAreCounted()
{
    // L-LEFTOVERS: on a disk without locks, half-made files are left and counted.
    Rig r;
    QVERIFY(put(r.folders.first() + QStringLiteral("/.lbpart-abc123-x.mp3"), "half"));
    QVERIFY(put(r.folders.first() + QStringLiteral("/.lbmove-abc123"), "half"));
    const std::function<int(int, int)> saved = scratchIo().flock;
    scratchIo().flock = [](int, int) {
        errno = ENOLCK;
        return -1;
    };
    QSignalSpy finished(r.shell->scanner(), &ScanRunner::finished);
    r.scan();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QTRY_VERIFY(!r.shell->scanner()->isRunning());
    scratchIo().flock = saved;
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; half-made files "
                       "linuxBee had left: 2 not checked")); // fix-h2a2d
    QVERIFY(QFileInfo::exists(r.folders.first() + QStringLiteral("/.lbpart-abc123-x.mp3")));
}

void LibraryShellScanUncheckedTest::aRefusedEarlierPartKeepsWhatTheSweepDid()
{
    // SR-REFUSED (the review's V): a scan stored a file at a time whose first part is refused
    // gives the library nothing more, but its report still carries what the sweep removed before
    // any part was looked at.
    QTemporaryDir dir;
    const QString music = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music");
    QDir().mkpath(music);
    QVERIFY(QFile::copy(
        QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), music + QStringLiteral("/one.mp3")));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"),
        music + QStringLiteral("/two.flac")));
    const QString leftover = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    const QString file = dir.path() + QStringLiteral("/library.db");
    std::unique_ptr<Library> library = Library::open(file);
    QVERIFY(library);
    QVERIFY(refuseNewTracks(file));
    ScanRunner runner(library.get());
    runner.setPartSize(1);
    QSignalSpy finished(&runner, &ScanRunner::finished);
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    runner.scan({ music }, o);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    const ScanReport report = finished.first().first().value<ScanReport>();
    QVERIFY(!report.refused.isEmpty());
    QCOMPARE(report.leftoversRemoved, QStringList({ leftover }));
    QVERIFY(!QFileInfo::exists(leftover));
}

QTEST_MAIN(LibraryShellScanUncheckedTest)
#include "tst_ui_libraryshell_scan_unchecked.moc"
