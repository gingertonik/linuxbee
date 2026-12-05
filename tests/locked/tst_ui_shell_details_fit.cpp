// LOCKED ACCEPTANCE TEST (2g-window: every line of either tooltip fitted to W, the start's step line
// included; the line cap counts the screen's height). Written by the planner, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be wrong
// is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library-shell.md (SH-SCAN-DETAILS, 2g-window). The review of fix-u2c:
// item 16, the step's line was not fitted, and one unfitted line wraps the whole tooltip; item 17,
// 40 lines are taller than a small screen. Run with the offscreen platform. Nothing is made on disk.
#include <QFontMetrics>
#include <QApplication>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScreen>
#include <QToolTip>
#include <QtTest>

#include "library/library.h"
#include "library/startleftovers.h"
#include "shell/details.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QStringList linesOf(const QString &tip)
{
    return tip.isEmpty() ? QStringList() : tip.split(QLatin1Char('\n'));
}

QString deep(const QString &name)
{
    return QStringLiteral("/srv/music/")
        + QStringList(12, QStringLiteral("A Folder With A Rather Long Name")).join(QLatin1Char('/'))
        + QLatin1Char('/') + name;
}

}

class ShellDetailsFitTest : public QObject {
    Q_OBJECT
private slots:
    void theStepLineIsFittedLikeTheRest();
    void theCapCountsTheScreensHeight();
    void theCapIsTheScreensOnThisScreen();
    void noTooltipIsTallerThanTheCap();
};

void ShellDetailsFitTest::theStepLineIsFittedLikeTheRest()
{
    // Item 16: the step's words at each end, the middle cut, no wider than W.
    const QString notice = QStringLiteral("The library was brought up to date (schema 1 to 3). A copy "
                                          "of it as it was before: ")
        + deep(QStringLiteral("library.db.schema-1"));
    StartLeftovers left;
    left.removedBesideLibrary << QStringLiteral("/d/.lbcopy-Ab12Cd");
    const QStringList lines = linesOf(startDetails(notice, left));
    QVERIFY(!lines.isEmpty());
    const QString first = lines.first();
    QVERIFY2(QFontMetrics(QToolTip::font()).horizontalAdvance(first) <= detailsWidth(), qPrintable(first));
    QVERIFY2(first.startsWith(QStringLiteral("The library was")), qPrintable(first));
    QVERIFY2(first.endsWith(QStringLiteral("schema-1")), qPrintable(first));
    QVERIFY(first.contains(QChar(0x2026)));
    // A step line that fits is said whole.
    QCOMPARE(linesOf(startDetails(QStringLiteral("The step."), left)).first(), QStringLiteral("The step."));
}

void ShellDetailsFitTest::theCapCountsTheScreensHeight()
{
    // Item 17: the smaller of 40 and (height - 100) / line spacing, never fewer than 5.
    QCOMPARE(detailsLineCapFor(1080, 16), 40);
    QCOMPARE(detailsLineCapFor(600, 16), 31);
    QCOMPARE(detailsLineCapFor(600, 20), 25);
    QCOMPARE(detailsLineCapFor(180, 16), 5);
    QCOMPARE(detailsLineCapFor(90, 16), 5);
}

void ShellDetailsFitTest::theCapIsTheScreensOnThisScreen()
{
    const QScreen *screen = QGuiApplication::primaryScreen();
    QVERIFY(screen);
    QCOMPARE(detailsLineCap(),
        detailsLineCapFor(screen->availableGeometry().height(), QFontMetrics(QToolTip::font()).lineSpacing()));
}

void ShellDetailsFitTest::noTooltipIsTallerThanTheCap()
{
    // 90 paths in three parts: neither tooltip has more lines than the cap, and every path is named
    // or counted.
    StartLeftovers left;
    ScanReport report;
    for (int i = 0; i < 30; ++i) {
        const QString n = QStringLiteral("%1").arg(i, 3, 10, QLatin1Char('0'));
        left.uncheckedAmongPlaylists << QStringLiteral("/d/playlists/.lbsave-b%1bb").arg(n);
        left.removedAmongPlaylists << QStringLiteral("/d/playlists/.lbsave-c%1cc").arg(n);
        left.removedBesideLibrary << QStringLiteral("/d/.lbcopy-d%1dd").arg(n);
        report.leftoversRemoved << QStringLiteral("/d/m/.lbsave-e%1ee").arg(n);
        report.leftoversUnchecked << QStringLiteral("/d/m/.lbsave-f%1ff").arg(n);
        report.setAsidePutBack << QStringLiteral("/d/m/g%1.mp3").arg(n);
    }
    const qsizetype cap = detailsLineCap();
    const QRegularExpression more(QStringLiteral("^\\s*and (\\d+) more$"));
    for (const QStringList &lines : { linesOf(startDetails(QStringLiteral("The step."), left)),
             linesOf(scanDetails(report)) }) {
        QVERIFY2(lines.size() <= cap, qPrintable(QStringLiteral("%1 > %2").arg(lines.size()).arg(cap)));
        qsizetype named = 0, counted = 0;
        for (const QString &line : lines) {
            if (line.startsWith(QStringLiteral("  /")))
                ++named;
            const QRegularExpressionMatch m = more.match(line);
            if (m.hasMatch())
                counted += m.captured(1).toLongLong();
        }
        QCOMPARE(named + counted, 90);
    }
}

QTEST_MAIN(ShellDetailsFitTest)
#include "tst_ui_shell_details_fit.moc"
