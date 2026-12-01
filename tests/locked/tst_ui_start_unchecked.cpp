// LOCKED ACCEPTANCE TEST (the start line counts what the opening could not check; the start
// tooltip goes with the start line; fix-h2a2f). Written by the reviewer, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-OPEN-LEFTOVERS, L-SCHEMA). The review of fix-h2a2d,
// item 3: the start line's tooltip outlived the line after `clearMessage()`. The window shows
// the start line and its tooltip through `MainWindow::showStartLine`, which the application's
// start calls. No file is made.
#include <QSettings>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

SchemaStep step()
{
    SchemaStep s;
    s.from = 1;
    s.to = 3;
    s.copyPath = QStringLiteral("/srv/") + QString(240, QLatin1Char('d'))
        + QStringLiteral("/library.db.schema-1");
    return s;
}

}

class StartUncheckedTest : public QObject {
    Q_OBJECT
private slots:
    void theWordsForWhatWasNotChecked();
    void everyPartFitsTheBar();
    void theTooltipGoesWithTheLine();
};

void StartUncheckedTest::theWordsForWhatWasNotChecked()
{
    QCOMPARE(startLine(SchemaStep(), 3, 2),
        QStringLiteral("Removed 3 half-made files linuxBee had left; 2 more were not checked "
                       "(left where they are)"));
    QCOMPARE(startLine(SchemaStep(), 3, 1),
        QStringLiteral("Removed 3 half-made files linuxBee had left; 1 more was not checked "
                       "(left where it is)"));
    QCOMPARE(startLine(SchemaStep(), 0, 2),
        QStringLiteral("2 half-made files linuxBee had left were not checked (left where they "
                       "are)"));
    QCOMPARE(startLine(SchemaStep(), 0, 1),
        QStringLiteral("1 half-made file linuxBee had left was not checked (left where it is)"));
    QCOMPARE(startLine(step(), 1, 1),
        QStringLiteral("Removed 1 half-made file linuxBee had left; 1 more was not checked (left "
                       "where it is); the library was brought up to date (schema 1 to 3), and a "
                       "copy of it as it was is beside it"));
    // As fix-h2a2d has it when nothing was left unchecked.
    QCOMPARE(startLine(SchemaStep(), 3, 0), startLine(SchemaStep(), 3));
    QCOMPARE(startLine(SchemaStep(), 0, 0), QString());
}

void StartUncheckedTest::everyPartFitsTheBar()
{
    QTemporaryDir dir;
    QSettings settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat);
    ActionRegistry actions;
    MainWindow window(&actions, &settings);
    window.resize(1280, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QString line = startLine(step(), 123, 456);
    window.showStartLine(line, schemaStepNotice(step()));
    QCOMPARE(window.statusBar()->currentMessage(), line);
    const int needs = window.statusBar()->fontMetrics().horizontalAdvance(line);
    QVERIFY2(needs <= window.statusBar()->width() - 24,
        qPrintable(
            QStringLiteral("needs %1, the bar is %2").arg(needs).arg(window.statusBar()->width())));
}

void StartUncheckedTest::theTooltipGoesWithTheLine()
{
    QTemporaryDir dir;
    QSettings settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat);
    ActionRegistry actions;
    MainWindow window(&actions, &settings);
    const QString notice = schemaStepNotice(step());
    const QString line = startLine(step(), 2, 0);
    window.showStartLine(line, notice);
    QCOMPARE(window.statusBar()->currentMessage(), line);
    QCOMPARE(window.statusBar()->toolTip(), notice);
    window.statusBar()->clearMessage(); // the line goes, and its tooltip with it
    QCOMPARE(window.statusBar()->toolTip(), QString());
    window.showStartLine(line, notice);
    QCOMPARE(window.statusBar()->toolTip(), notice);
    window.statusBar()->showMessage(QStringLiteral("another line"));
    QCOMPARE(window.statusBar()->toolTip(), QString());
    // A start line with no step has no tooltip.
    window.showStartLine(startLine(SchemaStep(), 2, 0), QString());
    QCOMPARE(window.statusBar()->toolTip(), QString());
    // Nothing to say: nothing shown.
    window.statusBar()->showMessage(QStringLiteral("kept"));
    window.showStartLine(QString(), notice);
    QCOMPARE(window.statusBar()->currentMessage(), QStringLiteral("kept"));
    QCOMPARE(window.statusBar()->toolTip(), QString());
}

QTEST_MAIN(StartUncheckedTest)
#include "tst_ui_start_unchecked.moc"
