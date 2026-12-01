// LOCKED ACCEPTANCE TEST (the scan line carries counts only and fits the bar; the paths are in the
// bar's tooltip; a refused scan keeps what it could not check; fix-h2a2d). Written by the reviewer,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A
// test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values are rules in docs/spec/library-shell.md (SH-MESSAGE, SH-SCAN-DETAILS),
// library.md (L-SETASIDE, L-LEFTOVERS, L-PARTS) and scan-runner.md (SR-REFUSED). The review of
// fix-h2a2a measured a scan line of 1442 px against a 1280 px bar. Files a scan cannot check are
// made with mode 000; a user who can read them anyway (root) skips those rows. The library, the
// music and the settings are this test's own. LINUXBEE_LEFTOVER_AGE is 0.
#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QToolTip>
#include <QtTest>

#include <unistd.h>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/details.h"
#include "shell/libraryshell.h"
#include "shell/scanrunner.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

// SH-SCAN-DETAILS (fix-u2c): a path line fitted to ui::detailsWidth(): the path shortened in its
// middle, `tail` (a reason in brackets) kept whole.
QString fitted(const QString &path, const QString &tail = QString())
{
    const QFontMetrics m(QToolTip::font());
    const int room = ui::detailsWidth() - m.horizontalAdvance(QStringLiteral("  "))
        - m.horizontalAdvance(tail);
    return QStringLiteral("  ") + m.elidedText(path, Qt::ElideMiddle, room) + tail;
}

// A line with a second path: the first shortened to half the room, the second to what is left.
QString fittedBeside(const QString &waiting, const QString &real)
{
    const QFontMetrics m(QToolTip::font());
    const int room = ui::detailsWidth() - m.horizontalAdvance(QStringLiteral("  "))
        - m.horizontalAdvance(QStringLiteral(" (beside ")) - m.horizontalAdvance(QStringLiteral(")"));
    const QString first = m.elidedText(waiting, Qt::ElideMiddle, room / 2);
    const QString second = m.elidedText(real, Qt::ElideMiddle, room - m.horizontalAdvance(first));
    return QStringLiteral("  ") + first + QStringLiteral(" (beside ") + second + QLatin1Char(')');
}

// SH-SCAN-DETAILS (fix-u2c): a tooltip of headings and plain path lines, each fitted.
QString elided(const QString &tip)
{
    const QFontMetrics metrics(QToolTip::font());
    QStringList lines = tip.split(QLatin1Char('\n'));
    for (QString &line : lines)
        line = line.startsWith(QStringLiteral("  /")) ? fitted(line.mid(2))
                                                    : metrics.elidedText(line, Qt::ElideMiddle,
                                                          ui::detailsWidth());
    return lines.join(QLatin1Char('\n'));
}

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// A file of mode 000: no scan can open it to check it.
bool locked(const QString &path, const QByteArray &bytes)
{
    return put(path, bytes) && QFile::setPermissions(path, QFileDevice::Permissions());
}

bool unreadable(const QString &path)
{
    return ::access(QFile::encodeName(path).constData(), R_OK) != 0;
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
    QString music;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> shell;

    Rig()
        : file(dir.path() + QStringLiteral("/library.db"))
        , music(QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music"))
        , library(Library::open(file))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        QDir().mkpath(music);
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"),
                music + QStringLiteral("/a.flac")))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.chooseFolders = [this] { return QStringList({ music }); };
        hooks.chooseFiles = [this] { return QStringList({ music + QStringLiteral("/a.flac") }); };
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
        QSignalSpy finished(shell->scanner(), &ScanRunner::finished);
        if (QAction *action = actions.action(QStringLiteral("file.scanFolders")))
            action->trigger();
        else
            QTest::qFail("no such action", __FILE__, __LINE__);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
        QTRY_VERIFY(!shell->scanner()->isRunning());
    }
    QString tip() const { return window.statusBar()->toolTip(); }
};

}

class LibraryShellScanWordsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void everyPartIsCountedAndFitsTheBar();
    void theReviewsLineFitsTheBar();
    void theTooltipListsTwentyAtMostPerPart();
    void theTooltipGoesWithTheLine();
    void aRefusedEarlierPartKeepsWhatItCouldNotCheck();
    void aRefusedStoringKeepsWhatItCouldNotCheck();
};

void LibraryShellScanWordsTest::initTestCase()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
}

void LibraryShellScanWordsTest::everyPartIsCountedAndFitsTheBar()
{
    // SH-MESSAGE: one clause for what Organise had set aside and one for the half-made files,
    // counts only, before the refusal's words; SH-SCAN-DETAILS: the paths in the bar's tooltip.
    Rig r;
    const QString waiting = r.music + QStringLiteral("/.linuxbee-replaced-1");
    QVERIFY(QDir().mkpath(waiting));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"),
        waiting + QStringLiteral("/old.mp3")));
    QVERIFY(put(waiting + QStringLiteral("/a.flac"), "the old a"));
    QVERIFY(locked(waiting + QStringLiteral("/z.mp3"), "the old z"));
    QVERIFY(put(r.music + QStringLiteral("/.lbpart-aaa111-x.mp3"), "half"));
    QVERIFY(locked(r.music + QStringLiteral("/.lbpart-bbb222-y.mp3"), "half"));
    QVERIFY(locked(r.music + QStringLiteral("/.lbmove-ccc333"), "half"));
    if (!unreadable(waiting + QStringLiteral("/z.mp3")))
        QSKIP("this user can read a file of mode 000 (root?)");
    r.window.resize(1280, 800);
    r.window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&r.window));
    r.scan();
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 2 added, 0 updated, 0 missing, 0 not audio; set aside by Organise: "
                       "1 put back, 1 kept, 1 not checked; half-made files linuxBee had left: 1 "
                       "removed, 2 not checked"));
    QCOMPARE(r.window.statusBar()->currentMessage(), r.shell->lastMessage());
    const int needs = r.window.statusBar()->fontMetrics().horizontalAdvance(r.shell->lastMessage());
    QVERIFY2(needs <= r.window.statusBar()->width() - 24,
        qPrintable(QStringLiteral("needs %1, the bar is %2")
                .arg(needs)
                .arg(r.window.statusBar()->width())));
    QCOMPARE(r.tip(), // fix-u2c: warnings first, each line fitted as SH-SCAN-DETAILS says
        QStringList({ QStringLiteral("Not checked, set aside by Organise (left where it is):"),
            fittedBeside(waiting + QStringLiteral("/z.mp3"), r.music + QStringLiteral("/z.mp3")),
            QStringLiteral("Half-made files not checked (left where they are):"),
            fitted(r.music + QStringLiteral("/.lbmove-ccc333")),
            fitted(r.music + QStringLiteral("/.lbpart-bbb222-y.mp3")),
            QStringLiteral("Kept, set aside by Organise (a file has its name):"),
            fittedBeside(waiting + QStringLiteral("/a.flac"), r.music + QStringLiteral("/a.flac")),
            QStringLiteral("Put back, set aside by Organise:"),
            fitted(r.music + QStringLiteral("/old.mp3")),
            QStringLiteral("Half-made files removed:"),
            fitted(r.music + QStringLiteral("/.lbpart-aaa111-x.mp3")) })
            .join(QLatin1Char('\n')));
}

void LibraryShellScanWordsTest::theReviewsLineFitsTheBar()
{
    // The review's case: one set-aside it could not check, deep in the music, and two half-made
    // files it could not check.
    Rig r;
    const QString deep = r.music
        + QStringLiteral("/Some Artist With A Long Name/An Album With A Rather Long Title (Deluxe "
                         "Edition)/Disc 1");
    const QString waiting = deep + QStringLiteral("/.linuxbee-replaced-1");
    QVERIFY(locked(
        waiting + QStringLiteral("/01 A Track Whose Title Goes On For Some Time.mp3"), "old"));
    QVERIFY(locked(r.music + QStringLiteral("/.lbpart-aaa111-x.mp3"), "half"));
    QVERIFY(locked(r.music + QStringLiteral("/.lbmove-ccc333"), "half"));
    if (!unreadable(r.music + QStringLiteral("/.lbmove-ccc333")))
        QSKIP("this user can read a file of mode 000 (root?)");
    r.window.resize(1280, 800);
    r.window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&r.window));
    r.scan();
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; set aside by Organise: "
                       "1 not checked; half-made files linuxBee had left: 2 not checked"));
    const int needs = r.window.statusBar()->fontMetrics().horizontalAdvance(r.shell->lastMessage());
    QVERIFY2(needs <= r.window.statusBar()->width() - 24,
        qPrintable(QStringLiteral("needs %1, the bar is %2")
                .arg(needs)
                .arg(r.window.statusBar()->width())));
}

void LibraryShellScanWordsTest::theTooltipListsTwentyAtMostPerPart()
{
    // SH-SCAN-DETAILS: at most 20 paths a part, then how many more; the line keeps the whole count.
    Rig r;
    for (int i = 0; i < 22; ++i)
        QVERIFY(put(r.music + QStringLiteral("/.lbpart-a%1-x.mp3").arg(i, 5, 10, QLatin1Char('0')),
            "half"));
    r.scan();
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 1 added, 0 updated, 0 missing, 0 not audio; half-made files "
                       "linuxBee had left: 22 removed"));
    QStringList want { QStringLiteral("Half-made files removed:") };
    for (int i = 0; i < 20; ++i)
        want << QStringLiteral("  ") + r.music
                + QStringLiteral("/.lbpart-a%1-x.mp3").arg(i, 5, 10, QLatin1Char('0'));
    want << QStringLiteral("  and 2 more");
    QCOMPARE(r.tip(), elided(want.join(QLatin1Char('\n')))); // fix-u1
}

void LibraryShellScanWordsTest::theTooltipGoesWithTheLine()
{
    // The tooltip belongs to the scan's line: another line of the shell, or anyone else's, takes
    // it away.
    Rig r;
    QVERIFY(put(r.music + QStringLiteral("/.lbpart-aaa111-x.mp3"), "half"));
    r.scan();
    QVERIFY(!r.tip().isEmpty());
    r.scan(); // nothing to say this time
    QCOMPARE(
        r.shell->lastMessage(), QStringLiteral("Scan: 0 added, 0 updated, 0 missing, 0 not audio"));
    QCOMPARE(r.tip(), QString());
    QVERIFY(put(r.music + QStringLiteral("/.lbpart-bbb222-y.mp3"), "half"));
    r.scan();
    QVERIFY(!r.tip().isEmpty());
    r.window.statusBar()->showMessage(QStringLiteral("another program's line"));
    QCOMPARE(r.tip(), QString());
    // A line of the shell's own that is not a scan's (Add Files) takes it away too.
    QVERIFY(put(r.music + QStringLiteral("/.lbpart-ccc333-z.mp3"), "half"));
    r.scan();
    QVERIFY(!r.tip().isEmpty());
    if (QAction *action = r.actions.action(QStringLiteral("file.addFiles")))
        action->trigger();
    else
        QFAIL("no such action");
    QVERIFY(r.shell->lastMessage().startsWith(QStringLiteral("Added ")));
    QCOMPARE(r.tip(), QString());
}

void LibraryShellScanWordsTest::aRefusedEarlierPartKeepsWhatItCouldNotCheck()
{
    // SR-REFUSED (the review of fix-h2a2a, J2): a scan stored a file at a time whose first part is
    // refused still reports what it could not check.
    QTemporaryDir dir;
    const QString music = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music");
    QVERIFY(QDir().mkpath(music));
    QVERIFY(QFile::copy(
        QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), music + QStringLiteral("/one.mp3")));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"),
        music + QStringLiteral("/two.flac")));
    const QString aside = music + QStringLiteral("/.linuxbee-replaced-1/z.mp3");
    const QString half = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(locked(aside, "old"));
    QVERIFY(locked(half, "half"));
    if (!unreadable(half))
        QSKIP("this user can read a file of mode 000 (root?)");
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
    QCOMPARE(report.setAsideUnchecked, QStringList({ aside }));
    QCOMPARE(report.leftoversUnchecked, QStringList({ half }));
}

void LibraryShellScanWordsTest::aRefusedStoringKeepsWhatItCouldNotCheck()
{
    // L-SETASIDE, L-LEFTOVERS (the review of fix-h2a2a, Q3): a storing the library refuses still
    // reports what the scan could not check, in one call of Library::scan.
    QTemporaryDir dir;
    const QString music = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music");
    QVERIFY(QDir().mkpath(music));
    QVERIFY(QFile::copy(
        QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), music + QStringLiteral("/one.mp3")));
    const QString aside = music + QStringLiteral("/.linuxbee-replaced-1/z.mp3");
    const QString half = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(locked(aside, "old"));
    QVERIFY(locked(half, "half"));
    if (!unreadable(half))
        QSKIP("this user can read a file of mode 000 (root?)");
    const QString file = dir.path() + QStringLiteral("/library.db");
    std::unique_ptr<Library> library = Library::open(file);
    QVERIFY(library);
    QVERIFY(refuseNewTracks(file));
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    const ScanReport report = library->scan({ music }, o);
    QVERIFY(!report.refused.isEmpty());
    QCOMPARE(report.setAsideUnchecked, QStringList({ aside }));
    QCOMPARE(report.leftoversUnchecked, QStringList({ half }));
}

QTEST_MAIN(LibraryShellScanWordsTest)
#include "tst_ui_libraryshell_scan_words.moc"
