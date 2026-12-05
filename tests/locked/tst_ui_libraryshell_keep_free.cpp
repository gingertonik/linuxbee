// PROPOSED TEST (reviewer rvg31, for the planner; G3-1 review). A section's kept tracks are let go
// with a write by this program, not in the next switch: the review timed the branch's switch back
// after a write at 17,000 rows 27 ms slower than main (272 against 246 ms), because the stale list
// was freed (15 ms) and a second list allocated inside the switch. Counted by keptSectionCount(),
// not timed. Offscreen; every file in a folder of its own.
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
        shell = std::make_unique<LibraryShell>(
            &window, &actions, library.get(), &playlists, &settings, ShellHooks { });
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

class LibraryShellKeepFreeTest : public QObject {
    Q_OBJECT
private slots:
    void eachSectionChosenIsKept();
    void aWriteByThisProgramLetsThemGo();
    void anotherProgramsWriteKeepsWhatIsChosen();
};

void LibraryShellKeepFreeTest::eachSectionChosenIsKept()
{
    Rig r;
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.shell->keptSectionCount(), 2);
    QVERIFY(r.choose(u"playing"));
    QCOMPARE(r.shell->keptSectionCount(), 2); // leaving a section keeps it
}

void LibraryShellKeepFreeTest::aWriteByThisProgramLetsThemGo()
{
    Rig r;
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"playing"));
    QVERIFY(r.library->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    QCOMPARE(r.shell->keptSectionCount(), 0); // with the write, not in the next switch
    const qint64 before = r.library->tracksRead();
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.library->tracksRead(), before + 4);
    QCOMPARE(r.rows(), 4);
    QCOMPARE(r.shell->keptSectionCount(), 1);
}

void LibraryShellKeepFreeTest::anotherProgramsWriteKeepsWhatIsChosen()
{
    Rig r;
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"playing"));
    std::unique_ptr<Library> other = Library::open(r.dbPath);
    QVERIFY(other);
    QVERIFY(other->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.rows(), 4);
    QCOMPARE(r.shell->keptSectionCount(), 2); // Music kept again; Inbox stale until chosen
}

QTEST_MAIN(LibraryShellKeepFreeTest)
#include "tst_ui_libraryshell_keep_free.moc"
