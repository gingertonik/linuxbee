// LOCKED ACCEPTANCE TEST (the scan line counts the set-asides not put back; the bar's tooltip says
// why, fits a 1080 px screen and never wraps; fix-u1). Written by the reviewer, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to
// be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library-shell.md (SH-MESSAGE, SH-SCAN-DETAILS) and library.md
// (L-SETASIDE). The review of fix-h2a2d: 25 deep paths in one part made a tooltip 1451 px high,
// since Qt wraps a long line, and five full parts would not fit a 1080 px screen even unwrapped;
// a tooltip cannot scroll. A folder of mode 0555 refuses a move and files of mode 000 cannot be
// checked (a user for whom they do not, root, skips those rows). The library, the music and the
// settings are this test's own. LINUXBEE_LEFTOVER_AGE is 0.
#include <QAction>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QToolTip>
#include <QtTest>

#include <sys/stat.h>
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

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool locked(const QString &path)
{
    return put(path, "x") && QFile::setPermissions(path, QFileDevice::Permissions());
}

bool unreadable(const QString &path)
{
    return ::access(QFile::encodeName(path).constData(), R_OK) != 0;
}

struct Rig {
    QTemporaryDir dir;
    QString music;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> shell;

    Rig()
        : music(QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music"))
        , library(Library::open(dir.path() + QStringLiteral("/library.db")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        QDir().mkpath(music);
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.chooseFolders = [this] { return QStringList({ music }); };
        shell = std::make_unique<LibraryShell>(
            &window, &actions, library.get(), &playlists, &settings, hooks);
    }
    ~Rig() { QFile::setPermissions(music, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); }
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
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 20000);
        QTRY_VERIFY(!shell->scanner()->isRunning());
    }
    QStringList tip() const
    {
        const QString t = window.statusBar()->toolTip();
        return t.isEmpty() ? QStringList() : t.split(QLatin1Char('\n'));
    }
};

// SH-SCAN-DETAILS (fix-u2c): a path line fitted to ui::detailsWidth(): the path shortened in its
// middle, `tail` (a reason in brackets) kept whole.
QString fitted(const QString &path, const QString &tail = QString())
{
    const QFontMetrics m(QToolTip::font());
    const int room = ui::detailsWidth() - m.horizontalAdvance(QStringLiteral("  "))
        - m.horizontalAdvance(tail);
    return QStringLiteral("  ") + m.elidedText(path, Qt::ElideMiddle, room) + tail;
}

}

class LibraryShellScanPutBackTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_LEFTOVER_AGE", "0"); }
    void notPutBackIsCountedAndItsReasonShown();
    void theTooltipFitsAScreenAndNeverWraps();
    void twentyInAPartAreAllNamed();
};

void LibraryShellScanPutBackTest::notPutBackIsCountedAndItsReasonShown()
{
    // SH-MESSAGE: `N not put back` after `kept` and before `not checked`; SH-SCAN-DETAILS: its
    // part, after Kept, each waiting path with its reason.
    Rig r;
    const QString waiting = r.music + QStringLiteral("/.linuxbee-replaced-1/a.mp3");
    QVERIFY(put(waiting, "the old a"));
    QVERIFY(QFile::setPermissions(r.music, QFile::ReadOwner | QFile::ExeOwner));
    if (::access(QFile::encodeName(r.music).constData(), W_OK) == 0)
        QSKIP("this user can write a folder of mode 0555 (root?)");
    r.scan();
    QCOMPARE(r.shell->lastMessage(),
        QStringLiteral("Scan: 0 added, 0 updated, 0 missing, 0 not audio; set aside by Organise: "
                       "1 not put back"));
    // fix-u2c: the path shortened in its middle, the reason kept whole (SH-SCAN-DETAILS).
    QCOMPARE(r.tip(),
        QStringList({ QStringLiteral("Not put back, set aside by Organise (left where it is):"),
            fitted(waiting, QStringLiteral(" (the folder could not be written)")) }));
}

void LibraryShellScanPutBackTest::theTooltipFitsAScreenAndNeverWraps()
{
    // SH-SCAN-DETAILS: at most 40 lines in all, the last `and N more` for every path not named;
    // each line fitted to ui::detailsWidth(), so none wraps (fix-u2c).
    Rig r;
    const QString deep = r.music + QLatin1Char('/')
        + QStringList(8, QStringLiteral("A Folder With A Rather Long Name For A Test"))
              .join(QLatin1Char('/'));
    int total = 0;
    for (int i = 0; i < 25; ++i) {
        const QString n = QStringLiteral("%1").arg(i, 3, 10, QLatin1Char('0'));
        // put back
        QVERIFY(put(deep + QStringLiteral("/.linuxbee-replaced-1/back%1.mp3").arg(n), "old"));
        // kept: a file has its name
        QVERIFY(put(deep + QStringLiteral("/.linuxbee-replaced-2/kept%1.mp3").arg(n), "old"));
        QVERIFY(put(deep + QStringLiteral("/kept%1.mp3").arg(n), "new"));
        // half-made, removed
        QVERIFY(put(deep + QStringLiteral("/.lbpart-a%1aa-x.mp3").arg(n), "half"));
        total += 3;
    }
    QVERIFY(locked(deep + QStringLiteral("/.lbpart-zzz999-y.mp3")));
    const bool canLock = unreadable(deep + QStringLiteral("/.lbpart-zzz999-y.mp3"));
    if (canLock) {
        for (int i = 0; i < 25; ++i) {
            const QString n = QStringLiteral("%1").arg(i, 3, 10, QLatin1Char('0'));
            QVERIFY(locked(deep + QStringLiteral("/.linuxbee-replaced-3/shut%1.mp3").arg(n)));
            if (i > 0)
                QVERIFY(locked(deep + QStringLiteral("/.lbpart-b%1bb-y.mp3").arg(n)));
        }
        total += 50;
    } else {
        QFile::setPermissions(
            deep + QStringLiteral("/.lbpart-zzz999-y.mp3"), QFile::ReadOwner | QFile::WriteOwner);
        ++total; // removed with the others
    }
    r.window.resize(1280, 800);
    r.window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&r.window));
    r.scan();
    const QStringList lines = r.tip();
    QVERIFY2(lines.size() <= 40, qPrintable(QString::number(lines.size())));
    const QFontMetrics metrics(QToolTip::font());
    qsizetype named = 0, counted = 0;
    for (const QString &line : lines) {
        QVERIFY2(metrics.horizontalAdvance(line) <= ui::detailsWidth(), qPrintable(line));
        if (line.startsWith(QStringLiteral("  /")) || line.startsWith(QStringLiteral("  \u2026")))
            ++named;
        const QString more = line.trimmed();
        if (more.startsWith(QStringLiteral("and ")) && more.endsWith(QStringLiteral(" more")))
            counted += more.mid(4, more.size() - 9).toLongLong();
    }
    QVERIFY(lines.last().startsWith(QStringLiteral("and ")));
    QCOMPARE(named + counted, qsizetype(total));
    QVERIFY2(lines.size() * metrics.lineSpacing() <= 1080 - 100,
        qPrintable(QStringLiteral("%1 px").arg(lines.size() * metrics.lineSpacing())));
    for (QDirIterator it(r.music, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
             QDirIterator::Subdirectories);
        it.hasNext();)
        QFile::setPermissions(it.next(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

void LibraryShellScanPutBackTest::twentyInAPartAreAllNamed()
{
    // At exactly 20 in a part: all 20 named, and no `and` line.
    Rig r;
    for (int i = 0; i < 20; ++i)
        QVERIFY(put(r.music + QStringLiteral("/.lbpart-a%1-x.mp3").arg(i, 5, 10, QLatin1Char('0')),
            "half"));
    r.scan();
    const QStringList lines = r.tip();
    QCOMPARE(lines.size(), 21);
    QCOMPARE(lines.first(), QStringLiteral("Half-made files removed:"));
    for (const QString &line : lines)
        QVERIFY2(!line.trimmed().startsWith(QStringLiteral("and ")), qPrintable(line));
}

QTEST_MAIN(LibraryShellScanPutBackTest)
#include "tst_ui_libraryshell_scan_putback.moc"
