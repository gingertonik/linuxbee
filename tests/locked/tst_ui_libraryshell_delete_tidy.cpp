// LOCKED ACCEPTANCE TEST (Delete Files tidies the trash and says so; fix-h2b). Written by the
// reviewer, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values are rules in docs/spec/library-shell.md (SH-DELETE) and delete-files.md
// (FD-TIDY). The trash is this test's own, under its own XDG_DATA_HOME.
#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "actions/actionregistry.h"
#include "library/library.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "tracklist/tracklistmodel.h"
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

struct Rig {
    QTemporaryDir dir;
    QString a, b, c, d;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> shell;
    bool yes = true;
    QStringList asked;
    int existedWhenAsked = 0; // how many of the four files were there at the question

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.path() + QStringLiteral("/xdg-data")));
        made(QStringLiteral("music/album"));
        a = put("basic.flac", "music/album/a.flac");
        b = put("basic.mp3", "music/album/b.mp3");
        c = put("basic.ogg", "music/album/c.ogg");
        d = put("basic.m4a", "music/d.m4a");
        for (const QString &p : { a, b, c, d })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.confirm = [this](const QString &question) {
            asked.append(question);
            existedWhenAsked = 0;
            for (const QString &p : { a, b, c, d })
                existedWhenAsked += QFileInfo::exists(p) ? 1 : 0;
            return yes;
        };
        shell = std::make_unique<LibraryShell>(
            &window, &actions, library.get(), &playlists, &settings, hooks);
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    QString put(const char *from, const char *to)
    {
        const QString target = dir.path() + QLatin1Char('/') + QLatin1String(to);
        if (!QFile::copy(
                QStringLiteral(LINUXBEE_TEST_DATA) + QStringLiteral("/tags/") + QLatin1String(from),
                target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        return target;
    }
    QString trashed(const char *name) const
    {
        return dir.path() + QStringLiteral("/xdg-data/Trash/files/") + QLatin1String(name);
    }
    qint64 id(const QString &path) const
    {
        const auto t = library->trackByPath(path);
        return t ? t->id : 0;
    }
    void select(const QStringList &paths)
    {
        QList<qint64> ids;
        for (const QString &p : paths)
            ids.append(id(p));
        shell->trackList()->selectTracks(ids);
    }
    void run()
    {
        if (QAction *action = actions.action(QStringLiteral("file.delete")))
            action->trigger();
        else
            QTest::qFail("no such action", __FILE__, __LINE__);
    }
};

#define NEED_DELETE(r)                                                                             \
    do {                                                                                           \
        if (!(r).shell->trackList() || !(r).actions.isImplemented(QStringLiteral("file.delete")))  \
            QFAIL("Delete Files has not been built");                                              \
    } while (false)

}

namespace {

bool put(const QString &path, const QByteArray &bytes, bool old)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.flush())
        return false;
    // The time is set after the bytes are out of QFile's buffer: a flush at close would stamp it
    // new.
    return !old
        || file.setFileTime(QDateTime(QDate(2020, 1, 1), QTime(0, 0), QTimeZone::UTC),
            QFileDevice::FileModificationTime);
}

}

class LibraryShellDeleteTidyTest : public QObject {
    Q_OBJECT
private slots:
    void theTidyIsSaid();
    void aCleanTrashSaysNothingMore();
};

void LibraryShellDeleteTidyTest::theTidyIsSaid()
{
    // SH-DELETE, FD-TIDY: an old record with no file goes; a file with no record and a file with an
    // empty record are counted together as files with no usable record, and both stay.
    Rig r;
    NEED_DELETE(r);
    const QString trash = r.dir.path() + QStringLiteral("/xdg-data/Trash");
    QVERIFY(put(trash + QStringLiteral("/info/gone.mp3.trashinfo"),
        "[Trash Info]\nPath=/x/gone.mp3\n", true));
    QVERIFY(put(trash + QStringLiteral("/files/wzYpcq"), "debris", false));
    QVERIFY(put(trash + QStringLiteral("/files/empty.mp3"), "empty", false));
    QVERIFY(put(trash + QStringLiteral("/info/empty.mp3.trashinfo"), "", true));
    r.select({ r.a });
    r.run();
    QTRY_VERIFY(!QFileInfo::exists(r.a));
    QCOMPARE(r.shell->lastMessage(),
        s(u"Moved 1 file to the trash; removed 1 trash record with no file; the trash holds 2 "
          u"files with no usable record"));
    QVERIFY(!QFileInfo::exists(trash + QStringLiteral("/info/gone.mp3.trashinfo")));
    QVERIFY(QFileInfo::exists(trash + QStringLiteral("/files/wzYpcq")));
    QVERIFY(QFileInfo::exists(trash + QStringLiteral("/files/empty.mp3")));
    QVERIFY(QFileInfo::exists(trash + QStringLiteral("/info/empty.mp3.trashinfo")));
}

void LibraryShellDeleteTidyTest::aCleanTrashSaysNothingMore()
{
    // A fresh record with no file is another program's, mid-trash: left, and not said.
    Rig r;
    NEED_DELETE(r);
    const QString trash = r.dir.path() + QStringLiteral("/xdg-data/Trash");
    QVERIFY(put(trash + QStringLiteral("/info/fresh.mp3.trashinfo"),
        "[Trash Info]\nPath=/x/fresh.mp3\n", false));
    r.select({ r.a });
    r.run();
    QTRY_VERIFY(!QFileInfo::exists(r.a));
    QCOMPARE(r.shell->lastMessage(), s(u"Moved 1 file to the trash"));
    QVERIFY(QFileInfo::exists(trash + QStringLiteral("/info/fresh.mp3.trashinfo")));
}

QTEST_MAIN(LibraryShellDeleteTidyTest)
#include "tst_ui_libraryshell_delete_tidy.moc"
