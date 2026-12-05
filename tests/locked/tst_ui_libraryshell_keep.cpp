// LOCKED ACCEPTANCE TEST (G3-1: a section chosen again while nothing was written in between is shown
// from the tracks the shell kept, and reads none; any write in between, by this program or another,
// reads them again). Written by the planner, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/library-shell.md (SH-KEEP) and library.md (L-STAMP). The probe of the
// view switch (logs/probe-g3-1.out, 17,000 rows): the read was 106 ms of 249, on every switch.
// Counted by `Library::tracksRead()`, not timed. Offscreen; every file in a folder of its own.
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

class LibraryShellKeepTest : public QObject {
    Q_OBJECT
private slots:
    void theStampStandsUntilAWrite();
    void aSectionChosenAgainReadsNothing();
    void aWriteInBetweenReadsAgain();
    void anotherProgramsWriteReadsAgain();
    void viewRefreshReadsAgain();
};

void LibraryShellKeepTest::theStampStandsUntilAWrite()
{
    Rig r;
    const auto one = r.library->readChangeStamp();
    const auto two = r.library->readChangeStamp();
    QVERIFY(!one.failed() && !two.failed());
    QVERIFY(one.value() == two.value());
    QVERIFY(r.library->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    const auto mine = r.library->readChangeStamp();
    QVERIFY(!mine.failed());
    QVERIFY(!(mine.value() == two.value()));
    // Another connection to the same database writes: the stamp moves too.
    std::unique_ptr<Library> other = Library::open(r.dbPath);
    QVERIFY(other);
    const QString f = r.put("basic.ogg", "inbox/f.ogg");
    QVERIFY(other->addFile(f, QStringLiteral("Inbox"), r.now) != 0);
    const auto theirs = r.library->readChangeStamp();
    QVERIFY(!theirs.failed());
    QVERIFY(!(theirs.value() == mine.value()));
}

void LibraryShellKeepTest::aSectionChosenAgainReadsNothing()
{
    Rig r;
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.rows(), 3);
    QVERIFY(r.choose(u"library:Inbox"));
    QCOMPARE(r.rows(), 1);
    const qint64 before = r.library->tracksRead();
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.library->tracksRead(), before);
    QCOMPARE(r.rows(), 3);
    QVERIFY(r.choose(u"library:Inbox"));
    QCOMPARE(r.library->tracksRead(), before);
    QCOMPARE(r.rows(), 1);
}

void LibraryShellKeepTest::aWriteInBetweenReadsAgain()
{
    Rig r;
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.library->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    const qint64 before = r.library->tracksRead();
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.library->tracksRead() > before);
    QCOMPARE(r.rows(), 4);
}

void LibraryShellKeepTest::anotherProgramsWriteReadsAgain()
{
    Rig r;
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"library:Inbox"));
    std::unique_ptr<Library> other = Library::open(r.dbPath);
    QVERIFY(other);
    QVERIFY(other->addFile(r.e, QStringLiteral("Music"), r.now) != 0);
    QVERIFY(r.choose(u"library:Music"));
    QCOMPARE(r.rows(), 4);
}

void LibraryShellKeepTest::viewRefreshReadsAgain()
{
    Rig r;
    QVERIFY(r.choose(u"library:Music"));
    QVERIFY(r.choose(u"library:Inbox"));
    QVERIFY(r.choose(u"library:Music"));
    const qint64 before = r.library->tracksRead();
    QAction *refresh = r.actions.action(s(u"view.refresh"));
    QVERIFY(refresh);
    refresh->trigger();
    QCOMPARE(r.library->tracksRead(), before + 3);
}

QTEST_MAIN(LibraryShellKeepTest)
#include "tst_ui_libraryshell_keep.moc"
