// LOCKED ACCEPTANCE TEST (TS-STALE: a save never writes over tags the library has not read). Written by
// the planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// The finding: logs/security-audit-2026-12-16.md, "stale-tag lost update" (toolsshell.cpp:308,
// library.cpp:366; code-plausible there, not reproduced). The editor and the tagging tools are given the
// tags the library holds, not the file's; a tool computes its change from them and the save writes it.
// When another program has retagged the file (or the file was replaced by another song) since the
// library last read it, the save writes the old song's values over the new ones. Expected values:
// docs/spec/tools-shell.md (TS-STALE). End to end on the offscreen platform: the real dialogs, the real
// tag writer, on copies of the fixtures in a temporary folder. "Another program" is writeTags called
// here, behind the library's back.
#include <QAction>
#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <utime.h>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "shell/libraryshell.h"
#include "shell/toolsshell.h"
#include "tageditor/tageditordialog.h"
#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/searchreplacepanel.h"
#include "tagtools/tagtooldialog.h"
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

const QString kOne = QStringLiteral("changed on disk since the library read it");

struct Rig {
    QTemporaryDir dir;
    QString a, b;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 12, 16), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> lib;
    std::unique_ptr<ToolsShell> tools;
    std::function<void(QDialog *)> work;

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.path() + QStringLiteral("/xdg-data")));
        made(QStringLiteral("music"));
        a = put("tags/basic.flac", "music/a.flac"); // Title "Flac Title"
        b = put("tags/basic.flac", "music/b.flac");
        for (const QString &p : { a, b })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        lib = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        tools = std::make_unique<ToolsShell>(&window, &actions, library.get(), lib.get(), &settings, [this](QDialog *dialog) {
            if (work)
                work(dialog);
        });
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    QString put(const char *from, const char *to)
    {
        const QString target = dir.path() + QLatin1Char('/') + QLatin1String(to);
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA) + QLatin1Char('/') + QLatin1String(from), target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        return target;
    }
    void select(const QStringList &paths)
    {
        QList<qint64> ids;
        for (const QString &p : paths)
            ids.append(library->trackByPath(p)->id);
        lib->trackList()->selectTracks(ids);
    }
    void run(const char16_t *id)
    {
        if (QAction *action = actions.action(s(id)))
            action->trigger();
        else
            QTest::qFail("no such action", __FILE__, __LINE__);
    }
    // Search & Replace on Title: "Flac" -> "FLAC", applied.
    void searchReplaceTitle()
    {
        work = [](QDialog *dialog) {
            auto *tool = qobject_cast<TagToolDialog *>(dialog);
            QVERIFY(tool);
            QVERIFY(qobject_cast<SearchReplacePanel *>(tool->panel()));
            auto *field = tool->findChild<QComboBox *>(s(u"fieldCombo"));
            QVERIFY(field);
            const int title = field->findText(s(u"Title"));
            QVERIFY(title >= 0);
            field->setCurrentIndex(title);
            tool->findChild<QLineEdit *>(s(u"findEdit"))->setText(s(u"Flac"));
            tool->findChild<QLineEdit *>(s(u"replaceEdit"))->setText(s(u"FLAC"));
            tool->apply(); // its answer is not this test's: what is on disk is
        };
        run(u"tools.tagging.searchReplace");
    }
    QString fileTitle(const QString &path) const { return readTags(path).tags.first(s(u"Title")); }
    QString heldTitle(const QString &path) const { return library->trackByPath(path)->tags.first(s(u"Title")); }
};

// Another program sets a title, behind the library's back.
void retag(const QString &path, const QString &title)
{
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { title });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
}

}

class ToolsShellStaleTest : public QObject {
    Q_OBJECT
private slots:
    void aToolDoesNotWriteOverAnotherProgramsTags();
    void aReplacedFileDoesNotGetTheOldSongsTags();
    void onlyTheChangedFileIsLeft();
    void aFileOnlyTouchedIsSaved();
};

void ToolsShellStaleTest::aToolDoesNotWriteOverAnotherProgramsTags()
{
    Rig r;
    retag(r.a, s(u"Another Song"));
    QCOMPARE(r.heldTitle(r.a), s(u"Flac Title")); // the library has not read it
    r.select({ r.a });
    r.searchReplaceTitle();
    QCOMPARE(r.fileTitle(r.a), s(u"Another Song")); // 931e1b1 writes "FLAC Title" here
    QCOMPARE(r.heldTitle(r.a), s(u"Another Song")); // and the library has read the file again
    QCOMPARE(r.tools->lastMessage(), s(u"No tags were saved: 1 file changed on disk since the library read it"));
}

void ToolsShellStaleTest::aReplacedFileDoesNotGetTheOldSongsTags()
{
    // Another song now sits under the same name (a re-rip, a file manager's replace).
    Rig r;
    const QString other = r.put("tags/basic.flac", "other.flac");
    retag(other, s(u"A Different Song"));
    QVERIFY(QFile::remove(r.a));
    QVERIFY(QFile::rename(other, r.a));
    r.select({ r.a });
    r.work = [](QDialog *dialog) {
        auto *editor = qobject_cast<TagEditorDialog *>(dialog);
        QVERIFY(editor);
        auto *album = editor->findChild<QLineEdit *>(s(u"field.Album"));
        QVERIFY(album);
        album->setFocus();
        album->selectAll();
        QTest::keyClicks(album, s(u"The Old Song's Album"));
        editor->save();
    };
    r.run(u"file.editTags");
    const ReadResult now = readTags(r.a);
    QCOMPARE(now.tags.first(s(u"Title")), s(u"A Different Song"));
    QVERIFY(now.tags.first(s(u"Album")) != s(u"The Old Song's Album")); // 931e1b1 writes it here
    QCOMPARE(r.heldTitle(r.a), s(u"A Different Song"));
    QVERIFY2(r.tools->lastMessage().contains(kOne), qPrintable(r.tools->lastMessage()));
}

void ToolsShellStaleTest::onlyTheChangedFileIsLeft()
{
    Rig r;
    retag(r.b, s(u"Another Song"));
    r.select({ r.a, r.b });
    r.searchReplaceTitle();
    QCOMPARE(r.fileTitle(r.a), s(u"FLAC Title")); // the file the library knew is saved
    QCOMPARE(r.fileTitle(r.b), s(u"Another Song")); // the other is left
    QCOMPARE(r.heldTitle(r.a), s(u"FLAC Title"));
    QCOMPARE(r.heldTitle(r.b), s(u"Another Song"));
    QCOMPARE(r.tools->lastMessage(),
        s(u"Saved tags of 1 track; 1 file not saved: it changed on disk since the library read it"));
}

void ToolsShellStaleTest::aFileOnlyTouchedIsSaved()
{
    // The rule is about tags, not times: a file whose time changed and whose tags did not is saved.
    Rig r;
    struct utimbuf later { 2000000000, 2000000000 };
    QCOMPARE(::utime(QFile::encodeName(r.a).constData(), &later), 0);
    r.select({ r.a });
    r.searchReplaceTitle();
    QCOMPARE(r.fileTitle(r.a), s(u"FLAC Title"));
    QCOMPARE(r.tools->lastMessage(), s(u"Saved tags of 1 track"));
}

QTEST_MAIN(ToolsShellStaleTest)
#include "tst_ui_toolsshell_stale.moc"
