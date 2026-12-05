// LOCKED ACCEPTANCE TEST (G3-1b round 2: the model keeps only the lists the shell keeps; a write lets
// them go with the shell's, not inside a later switch). Written by the planner, on the rig of
// tst_ui_libraryshell_keep.cpp, not by the builder. The builder makes these pass by changing src/,
// never by editing this file.
//
// Expected values: docs/spec/track-list.md (T-REUSE, round 2), library-shell.md (SH-KEEP). The review
// of G3-1b: after six Music lists made by writes the model held 358 MB against main's 183.
#include <QAction>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "shell/libraryshell.h"
#include "tracklist/tracklistmodel.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

QString fixture(const char *name)
{
    return QStringLiteral(LINUXBEE_TEST_DATA) + QStringLiteral("/tags/") + QLatin1String(name);
}

struct Rig {
    QTemporaryDir dir;
    QString a, b, c, d, e, dbPath;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 12, 5), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> shell;

    Rig()
        : dbPath(dir.path() + QStringLiteral("/library.db"))
        , library(Library::open(dir.path() + QStringLiteral("/library.db")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        made(QStringLiteral("inbox"));
        a = put("basic.flac", "music/a.flac");
        b = put("basic.mp3", "music/b.mp3");
        c = put("basic.ogg", "music/c.ogg");
        d = put("basic.flac", "inbox/d.flac");
        e = put("basic.mp3", "music/e.mp3");
        if (!library)
            QTest::qFail("the library does not open", __FILE__, __LINE__);
        for (const QString &p : { a, b, c })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go in", __FILE__, __LINE__);
        if (library->addFile(d, QStringLiteral("Inbox"), now) == 0)
            QTest::qFail("a fixture did not go in", __FILE__, __LINE__);
        shell = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    QString put(const char *from, const char *to)
    {
        const QString target = dir.path() + QLatin1Char('/') + QLatin1String(to);
        if (!QFile::copy(fixture(from), target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
        return target;
    }
    bool choose(const char16_t *node) { return shell->navigator()->selectNode(s(node)); }
    int rows() const { return shell->model()->rowCount(); }
};

}

class LibraryShellKeepModelTest : public QObject {
    Q_OBJECT
private slots:
    void theModelKeepsWhatTheShellKeeps();
};

void LibraryShellKeepModelTest::theModelKeepsWhatTheShellKeeps()
{
    Rig r;
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.shell->keptSectionCount(), 2);
    QCOMPARE(r.shell->model()->keptLists(), 2);
    // A write by this program: the shell lets its sections go, and the model its copies, at once.
    QVERIFY(r.library->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    QCOMPARE(r.shell->keptSectionCount(), 0);
    QVERIFY2(r.shell->model()->keptLists() <= 1, qPrintable(QString::number(r.shell->model()->keptLists())));
}

QTEST_MAIN(LibraryShellKeepModelTest)
#include "tst_ui_libraryshell_keep_model.moc"
