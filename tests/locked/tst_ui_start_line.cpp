// LOCKED ACCEPTANCE TEST (the window's start line puts the count first and no path, and fits the
// bar; fix-h2a2d). Written by the reviewer, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SCHEMA, L-OPEN-LEFTOVERS). The review of fix-h2a2c
// (needs-planner 4): the removed count came after the schema line's full path, and a data path 32
// characters longer than the review's cut it at 1280 px. `startLine` makes the line the
// application shows; the copy's place stays on standard error and in the bar's tooltip
// (schemaStepNotice). No file is made.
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

SchemaStep step(const QString &copyPath)
{
    SchemaStep s;
    s.from = 1;
    s.to = 3;
    s.copyPath = copyPath;
    return s;
}

QString longCopy()
{
    return QStringLiteral("/srv/") + QString(240, QLatin1Char('d'))
        + QStringLiteral("/.local/share/linuxbee/library.db.schema-1");
}

}

class StartLineTest : public QObject {
    Q_OBJECT
private slots:
    void theCountComesFirstAndNoPath();
    void eachAlone();
    void nothingToSay();
    void itFitsTheBarWhateverThePath();
};

void StartLineTest::theCountComesFirstAndNoPath()
{
    QCOMPARE(startLine(step(longCopy()), 3),
        QStringLiteral("Removed 3 half-made files linuxBee had left; the library was brought up "
                       "to date (schema 1 to 3), and a copy of it as it was is beside it"));
    QVERIFY(!startLine(step(longCopy()), 3).contains(QLatin1Char('/')));
}

void StartLineTest::eachAlone()
{
    QCOMPARE(
        startLine(SchemaStep(), 1), QStringLiteral("Removed 1 half-made file linuxBee had left"));
    QCOMPARE(
        startLine(SchemaStep(), 2), QStringLiteral("Removed 2 half-made files linuxBee had left"));
    QCOMPARE(startLine(step(longCopy()), 0),
        QStringLiteral("The library was brought up to date (schema 1 to 3), and a copy of it as "
                       "it was is beside it"));
    // The whole notice, with the copy's place, is as it was (standard error, the tooltip).
    QCOMPARE(schemaStepNotice(step(QStringLiteral("/d/library.db.schema-1"))),
        QStringLiteral("The library was brought up to date (schema 1 to 3). A copy of it as it "
                       "was before: /d/library.db.schema-1"));
}

void StartLineTest::nothingToSay()
{
    QCOMPARE(startLine(SchemaStep(), 0), QString());
}

void StartLineTest::itFitsTheBarWhateverThePath()
{
    QTemporaryDir dir;
    QSettings settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat);
    ActionRegistry actions;
    MainWindow window(&actions, &settings);
    window.resize(1280, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QString line = startLine(step(longCopy()), 123);
    window.statusBar()->showMessage(line);
    QCOMPARE(window.statusBar()->currentMessage(), line);
    const int needs = window.statusBar()->fontMetrics().horizontalAdvance(line);
    QVERIFY2(needs <= window.statusBar()->width() - 24,
        qPrintable(
            QStringLiteral("needs %1, the bar is %2").arg(needs).arg(window.statusBar()->width())));
}

QTEST_MAIN(StartLineTest)
#include "tst_ui_start_line.moc"
