// LOCKED ACCEPTANCE TEST (2g-window: on a short screen the tooltips have fewer than 40 lines). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library-shell.md (SH-SCAN-DETAILS, 2g-window, the cap). The default
// offscreen screen is tall enough that the cap there is 40, so this test starts the offscreen
// platform itself with one screen 800 px wide and 300 px high (its `configfile` option). Nothing is
// made on disk but that file, in a folder of its own.
#include <QApplication>
#include <QFile>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScreen>
#include <QTemporaryDir>
#include <QToolTip>
#include <QtTest>

#include "library/library.h"
#include "library/startleftovers.h"
#include "shell/details.h"

using namespace linuxbee;
using namespace linuxbee::ui;

class ShellDetailsShortTest : public QObject {
    Q_OBJECT
private slots:
    void theScreenIsShort();
    void theTooltipsHaveNoMoreLinesThanTheShortScreensCap();
};

void ShellDetailsShortTest::theScreenIsShort()
{
    const QScreen *screen = QGuiApplication::primaryScreen();
    QVERIFY(screen);
    QCOMPARE(screen->geometry().height(), 300);
    QVERIFY2(detailsLineCap() < 40, qPrintable(QString::number(detailsLineCap())));
}

void ShellDetailsShortTest::theTooltipsHaveNoMoreLinesThanTheShortScreensCap()
{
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
    for (const QString &tip : { startDetails(QStringLiteral("The step."), left), scanDetails(report) }) {
        const QStringList lines = tip.split(QLatin1Char('\n'));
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

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    if (!dir.isValid())
        return 1;
    const QString config = dir.filePath(QStringLiteral("screens.json"));
    QFile file(config);
    if (!file.open(QIODevice::WriteOnly)
        || file.write(R"({"screens": [{"name": "short", "x": 0, "y": 0, "width": 800, "height": 300,
                          "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}]})")
            <= 0)
        return 1;
    file.close();
    qputenv("QT_QPA_PLATFORM", QByteArray("offscreen:configfile=") + QFile::encodeName(config));
    QApplication app(argc, argv);
    ShellDetailsShortTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_ui_shell_details_short.moc"
