// LOCKED ACCEPTANCE TEST (the tooltips behind the scan's line and the start line: warnings first,
// a line's tail kept whole, the width fitted to the screen, and the start's paths; fix-u2c).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library-shell.md (SH-SCAN-DETAILS) and library.md
// (L-OPEN-LEFTOVERS). The review of fix-u1: item 3, the 40 lines went to the harmless parts first;
// item 4, the middle elision of a kept line cut its `(beside PATH)`; item 7, on a screen under
// about 910 px a line of 900 px wrapped (1298 px high on an 800 px screen). The review of
// fix-h2a2f, item 2: the start's paths went only to standard error, which a desktop start never
// shows. Run with the offscreen platform, whose screen is 800 px wide. Nothing is made on disk.
#include <QApplication>
#include <QFontMetrics>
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

QStringList headingsOf(const QString &tip)
{
    QStringList out;
    for (const QString &line : linesOf(tip))
        if (!line.startsWith(QLatin1Char(' ')))
            out << line;
    return out;
}

// A path deep enough that no line of it fits.
QString deep(const QString &name)
{
    return QStringLiteral("/srv/music/")
        + QStringList(12, QStringLiteral("A Folder With A Rather Long Name")).join(QLatin1Char('/'))
        + QLatin1Char('/') + name;
}

NotPutBack notPutBack(const QString &waiting, const QString &why)
{
    NotPutBack one;
    one.waiting = waiting;
    one.why = why;
    return one;
}

NotRemovedFile notRemoved(const QString &path, const QString &why)
{
    NotRemovedFile one;
    one.path = path;
    one.why = why;
    return one;
}

}

class ShellDetailsTest : public QObject {
    Q_OBJECT
private slots:
    void theWidthIsTheScreensWhenItIsNarrow();
    void theWarningsComeFirst();
    void aKeptLineKeepsItsTail();
    void aReasonIsNeverCut();
    void noLineIsWiderThanTheWidth();
    void theStartTooltipNamesThePaths();
    void theStartTooltipWithNoStep();
    void theStartTooltipHasTheSameCap();
};

void ShellDetailsTest::theWidthIsTheScreensWhenItIsNarrow()
{
    // Item 7: 900 px, or the screen's available width less 100 px when that is less.
    const QScreen *screen = QGuiApplication::primaryScreen();
    QVERIFY(screen);
    QCOMPARE(detailsWidth(), std::min(900, screen->availableGeometry().width() - 100));
}

void ShellDetailsTest::theWarningsComeFirst()
{
    // Item 3: what was left and must be looked at comes before what went well.
    ScanReport r;
    r.setAsidePutBack << QStringLiteral("/m/a.mp3");
    r.setAsideKept << QStringLiteral("/m/.linuxbee-replaced-1/b.mp3");
    r.setAsideNotPutBack << notPutBack(
        QStringLiteral("/m/.linuxbee-replaced-1/c.mp3"), QStringLiteral("the disk is read-only"));
    r.setAsideUnchecked << QStringLiteral("/m/.linuxbee-replaced-1/d.mp3");
    r.leftoversRemoved << QStringLiteral("/m/.lbpart-aaa111-x.mp3");
    r.leftoversUnchecked << QStringLiteral("/m/.lbmove-ccc333");
    QCOMPARE(headingsOf(scanDetails(r)),
        QStringList({ QStringLiteral("Not put back, set aside by Organise (left where it is):"),
            QStringLiteral("Not checked, set aside by Organise (left where it is):"),
            QStringLiteral("Half-made files not checked (left where they are):"),
            QStringLiteral("Kept, set aside by Organise (a file has its name):"),
            QStringLiteral("Put back, set aside by Organise:"),
            QStringLiteral("Half-made files removed:") }));
}

void ShellDetailsTest::aKeptLineKeepsItsTail()
{
    // Item 4: each path of the line is shortened in its middle; ` (beside `, the name of the
    // file beside and the closing bracket stay.
    ScanReport r;
    const QString waiting = deep(QStringLiteral(".linuxbee-replaced-1/the kept one.mp3"));
    r.setAsideKept << waiting;
    const QStringList lines = linesOf(scanDetails(r));
    QCOMPARE(lines.size(), 2);
    const QString line = lines.at(1);
    QVERIFY2(line.startsWith(QStringLiteral("  /srv/")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("the kept one.mp3 (beside /srv/")), qPrintable(line));
    QVERIFY2(line.endsWith(QStringLiteral("/the kept one.mp3)")), qPrintable(line));
    QVERIFY2(QFontMetrics(QToolTip::font()).horizontalAdvance(line) <= detailsWidth(),
        qPrintable(line));
}

void ShellDetailsTest::aReasonIsNeverCut()
{
    ScanReport r;
    r.setAsideNotPutBack << notPutBack(deep(QStringLiteral(".linuxbee-replaced-1/c.mp3")),
        QStringLiteral("the folder could not be written"));
    const QStringList lines = linesOf(scanDetails(r));
    QCOMPARE(lines.size(), 2);
    QVERIFY2(lines.at(1).endsWith(QStringLiteral("/c.mp3 (the folder could not be written)")),
        qPrintable(lines.at(1)));
    QVERIFY2(QFontMetrics(QToolTip::font()).horizontalAdvance(lines.at(1)) <= detailsWidth(),
        qPrintable(lines.at(1)));
}

void ShellDetailsTest::noLineIsWiderThanTheWidth()
{
    // Item 7: on the 800 px screen of this run, no line is wider than 700 px, so none wraps.
    ScanReport r;
    for (int i = 0; i < 5; ++i) {
        const QString n = QString::number(i);
        r.setAsidePutBack << deep(QStringLiteral("back") + n + QStringLiteral(".mp3"));
        r.setAsideKept << deep(QStringLiteral(".linuxbee-replaced-1/kept") + n
            + QStringLiteral(".mp3"));
        r.leftoversRemoved << deep(QStringLiteral(".lbpart-aaa11") + n + QStringLiteral("-x.mp3"));
    }
    const QFontMetrics metrics(QToolTip::font());
    const QStringList lines = linesOf(scanDetails(r));
    QCOMPARE(lines.size(), 18);
    for (const QString &line : lines)
        QVERIFY2(metrics.horizontalAdvance(line) <= detailsWidth(), qPrintable(line));
}

void ShellDetailsTest::theStartTooltipNamesThePaths()
{
    // The review of fix-h2a2f, item 2: the step's whole line first, when one ran, then what the
    // start line counts, warnings first: not removed, not checked, removed.
    StartLeftovers left;
    left.removedBesideLibrary << QStringLiteral("/d/.lbcopy-Ab12Cd");
    left.removedAmongPlaylists << QStringLiteral("/d/playlists/.lbsave-ab12cd");
    left.uncheckedAmongPlaylists << QStringLiteral("/d/playlists/Rock/.lbsave-cd34ef");
    left.notRemovedBesideLibrary << notRemoved(
        QStringLiteral("/d/.lbcopy-Zz99Yy"), QStringLiteral("the disk is read-only"));
    const QString notice = QStringLiteral("The library was brought up to date (schema 1 to 3). A "
                                          "copy of it as it was before: /d/library.db.schema-1");
    QCOMPARE(linesOf(startDetails(notice, left)),
        QStringList({ notice,
            QStringLiteral("Half-made files not removed (left where they are):"),
            QStringLiteral("  /d/.lbcopy-Zz99Yy (the disk is read-only)"),
            QStringLiteral("Half-made files not checked (left where they are):"),
            QStringLiteral("  /d/playlists/Rock/.lbsave-cd34ef"),
            QStringLiteral("Half-made files removed:"), QStringLiteral("  /d/.lbcopy-Ab12Cd"),
            QStringLiteral("  /d/playlists/.lbsave-ab12cd") }));
}

void ShellDetailsTest::theStartTooltipWithNoStep()
{
    StartLeftovers left;
    left.removedBesideLibrary << QStringLiteral("/d/.lbcopy-Ab12Cd");
    QCOMPARE(linesOf(startDetails(QString(), left)),
        QStringList({ QStringLiteral("Half-made files removed:"),
            QStringLiteral("  /d/.lbcopy-Ab12Cd") }));
    QCOMPARE(startDetails(QString(), StartLeftovers()), QString());
}

void ShellDetailsTest::theStartTooltipHasTheSameCap()
{
    // At most 40 lines in all, the step's line included; every path is named or counted.
    StartLeftovers left;
    for (int i = 0; i < 30; ++i) {
        const QString n = QStringLiteral("%1").arg(i, 3, 10, QLatin1Char('0'));
        left.notRemovedAmongPlaylists << notRemoved(
            QStringLiteral("/d/playlists/.lbsave-a%1aa").arg(n), QStringLiteral("x"));
        left.uncheckedAmongPlaylists << QStringLiteral("/d/playlists/.lbsave-b%1bb").arg(n);
        left.removedAmongPlaylists << QStringLiteral("/d/playlists/.lbsave-c%1cc").arg(n);
    }
    const QStringList lines = linesOf(startDetails(QStringLiteral("The step."), left));
    QVERIFY2(lines.size() <= 40, qPrintable(QString::number(lines.size())));
    QCOMPARE(lines.first(), QStringLiteral("The step."));
    qsizetype named = 0, counted = 0;
    const QRegularExpression more(QStringLiteral("^\\s*and (\\d+) more$"));
    for (const QString &line : lines) {
        if (line.startsWith(QStringLiteral("  /")))
            ++named;
        const QRegularExpressionMatch m = more.match(line);
        if (m.hasMatch())
            counted += m.captured(1).toLongLong();
    }
    QCOMPARE(named + counted, 90);
}

QTEST_MAIN(ShellDetailsTest)
#include "tst_ui_shell_details.moc"
