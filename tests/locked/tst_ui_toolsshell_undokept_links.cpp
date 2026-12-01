// LOCKED ACCEPTANCE TEST (the tools shell: the kept covers and links). Written by the reviewer, not
// the builder.
// The builder makes these pass by changing src/, never by editing this file.
// A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values are rules in docs/spec/tools-shell.md (TS-UNDO, "The run folder", "Covers kept
// from a run that was stopped"). The write-path audit of undo (2026-11-18, A5): a run killed in the
// middle of an undo of 10,000 files left 8,647 of them without their covers, and the next start
// deleted the 200 MB of covers the undo still held. Every test names a cache folder of its own
// before a shell is made; nothing of the user's is looked at.
// The review of fix-undo-a5 (2026-12-01, N2): a `kept-` folder that is a link was counted, a dead
// run whose `pictures` is a link was kept as if it held covers, and a rename over a `kept-` name
// that was there replaced it; no locked row caught them. The rig below is the one of
// tst_ui_toolsshell_undokept.cpp.
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QLockFile>
#include <QStandardPaths>
#include <QtTest>

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include "actions/actionregistry.h"
#include "convert/convertdialog.h"
#include "mainwindow/mainwindow.h"
#include "organise/organisedialog.h"
#include "preferences/hotkeyspage.h"
#include "preferences/preferencesdialog.h"
#include "shell/libraryshell.h"
#include "shell/toolsshell.h"
#include "tageditor/tageditordialog.h"
#include "tagtools/capitalisepanel.h"
#include "tagtools/searchreplacepanel.h"
#include "tagtools/removetagspanel.h"
#include "tagtools/tagtooldialog.h"
#include "tagundo/tagundo.h"
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

QStringList sorted(QStringList list)
{
    list.sort();
    return list;
}

struct Rig {
    QTemporaryDir dir;
    QString a, b, tone;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> lib;
    std::unique_ptr<ToolsShell> tools;
    int presented = 0;
    QString kind; // class name of the dialog last presented
    QPointer<QDialog> last;
    std::function<void(QDialog *)> work; // what "the user" does with the dialog

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        a = put("tags/basic.flac", "music/a.flac");
        b = put("tags/basic.m4a", "music/b.m4a");
        tone = put("convert/tone.flac", "music/tone.flac");
        for (const QString &p : { a, b, tone })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        lib = std::make_unique<LibraryShell>(
            &window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        tools = std::make_unique<ToolsShell>(
            &window, &actions, library.get(), lib.get(), &settings, [this](QDialog *dialog) {
                ++presented;
                last = dialog;
                kind = QString::fromLatin1(dialog->metaObject()->className());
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
        if (!QFile::copy(
                QStringLiteral(LINUXBEE_TEST_DATA) + QLatin1Char('/') + QLatin1String(from),
                target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        return target;
    }
    void run(const char16_t *id)
    {
        if (QAction *action = actions.action(s(id)))
            action->trigger();
        else
            QTest::qFail("no such action", __FILE__, __LINE__);
    }
    void select(const QStringList &paths)
    {
        QList<qint64> ids;
        for (const QString &p : paths)
            if (const auto t = library->trackByPath(p))
                ids.append(t->id);
        lib->trackList()->selectTracks(ids);
    }
    QString title(const QString &path) const
    {
        const auto t = library->trackByPath(path);
        return t ? t->tags.first(QStringLiteral("Title")) : QStringLiteral("NOT IN THE LIBRARY");
    }
};

void type(QDialog *dialog, const char16_t *name, const QString &text)
{
    if (auto *edit = dialog->findChild<QLineEdit *>(s(name))) {
        // Keys, as a person types: a line edit knows it was modified only then.
        edit->setFocus();
        edit->selectAll();
        if (text.isEmpty())
            QTest::keyClick(edit, Qt::Key_Delete);
        else
            QTest::keyClicks(edit, text);
    } else {
        QTest::qFail(
            qPrintable(QStringLiteral("no line edit named ") + s(name)), __FILE__, __LINE__);
    }
}

qint64 idOf(const Rig &r, const QString &path)
{
    const auto t = r.library->trackByPath(path);
    return t ? t->id : 0;
}

// Every id the library reported as updated, in order.
QList<qint64> updated(const QSignalSpy &spy)
{
    QList<qint64> ids;
    for (const QList<QVariant> &call : spy)
        ids += call.at(0).value<QList<qint64>>();
    return ids;
}

#define NEED_UNDO(r)                                                                               \
    do {                                                                                           \
        if (!(r).tools->tagUndo())                                                                 \
            QFAIL("the shell has no undo");                                                        \
    } while (false)

// Changes the album of the selected tracks in the tag editor.
void editAlbum(Rig &r, const QString &album)
{
    r.work = [&r, album](QDialog *dialog) {
        auto *editor = qobject_cast<TagEditorDialog *>(dialog);
        if (!editor)
            QFAIL("not the tag editor");
        type(editor, u"field.Album", album);
        QVERIFY(editor->save());
    };
    r.run(u"file.editTags");
}

QString album(const Rig &r, const QString &path)
{
    const auto t = r.library->trackByPath(path);
    return t ? t->tags.first(QStringLiteral("Album")) : QStringLiteral("NOT IN THE LIBRARY");
}

// A cache folder of this test's own, named before the shell is made.
struct Cache {
    QTemporaryDir dir;
    explicit Cache(const QString &under = QString())
    {
        qputenv("XDG_CACHE_HOME",
            QFile::encodeName(under.isEmpty() ? dir.path() + QStringLiteral("/cache") : under));
    }
    QString root() const { return dir.path() + QStringLiteral("/cache/linuxbee/undo"); }
    QStringList runs() const
    {
        return QDir(root()).entryList({ QStringLiteral("run-*") },
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
    }
};

void write(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        QTest::qFail("could not write a file", __FILE__, __LINE__);
}

QStringList listing(const QString &folder)
{
    return QDir(folder).entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
}

int pictureCount(const QString &path)
{
    return int(readTags(path).tags.pictures.size());
}

TagChanges noPictures()
{
    TagChanges c;
    c.pictures = QList<Picture> { };
    return c;
}

QString root(const Cache &cache)
{
    return cache.root();
}

// The entries of the root whose names begin `kept-`.
QStringList keptFolders(const Cache &cache)
{
    return QDir(cache.root())
        .entryList({ QStringLiteral("kept-*") },
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
}

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

const QString where = QStringLiteral(", in linuxbee/undo under the cache folder");

} // namespace

class ToolsShellUndoKeptLinksTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aKeptFolderThatIsALinkIsNotCounted();
    void aDeadRunWhosePicturesIsALinkGoesAndWhatItPointsToStays();
    void aKeptNameThatIsTakenLeavesTheRunAsItIs();
};

void ToolsShellUndoKeptLinksTest::init()
{
    // The rig's helpers that these rows do not call.
    (void)&sorted;
    (void)&album;
    (void)&idOf;
    (void)&updated;
    (void)&type;
    (void)&editAlbum;
    (void)&pictureCount;
    (void)&noPictures;
}

// TS-UNDO, covers kept: a `kept-` entry that is a link is not a folder of ours, and what it points
// to is not counted.
void ToolsShellUndoKeptLinksTest::aKeptFolderThatIsALinkIsNotCounted()
{
    Cache cache;
    const QString r0 = root(cache);
    write(r0 + QStringLiteral("/kept-20261101-000000-aaaaaa/pictures/one.picture"), "a");
    write(cache.dir.path() + QStringLiteral("/outside/pictures/two.picture"), "b");
    QVERIFY(QFile::link(cache.dir.path() + QStringLiteral("/outside"),
        r0 + QStringLiteral("/kept-20261102-000000-linked")));
    Rig r;
    NEED_UNDO(r);
    QCOMPARE(r.tools->lastMessage(),
        QStringLiteral("1 picture an undo held when linuxBee was stopped is kept in "
                       "kept-20261101-000000-aaaaaa")
            + where);
    QVERIFY(QFileInfo(r0 + QStringLiteral("/kept-20261102-000000-linked")).isSymLink());
    QVERIFY(QFileInfo::exists(cache.dir.path() + QStringLiteral("/outside/pictures/two.picture")));
}

// TS-UNDO: a `pictures` that is a link holds no picture of ours. A dead run whose `pictures` is a
// link has no covers: it goes, the link itself and never what the link points to.
void ToolsShellUndoKeptLinksTest::aDeadRunWhosePicturesIsALinkGoesAndWhatItPointsToStays()
{
    Cache cache;
    const QString r0 = root(cache);
    const QString outside = cache.dir.path() + QStringLiteral("/outside");
    write(outside + QStringLiteral("/one.picture"), "cover");
    write(r0 + QStringLiteral("/run-dead09/kept.jsonl"), "{}\n");
    QVERIFY(QFile::link(outside, r0 + QStringLiteral("/run-dead09/pictures")));
    Rig r;
    NEED_UNDO(r);
    QVERIFY(!QFileInfo::exists(r0 + QStringLiteral("/run-dead09")));
    QCOMPARE(keptFolders(cache), QStringList());
    QCOMPARE(bytesOf(outside + QStringLiteral("/one.picture")), QByteArray("cover"));
    QCOMPARE(r.tools->lastMessage(), QString());
}

// TS-UNDO: the rename to `kept-` is never over a name that is there. When that name is taken, the
// rename fails, the dead run is left as it is, and the folder of that name is untouched. (Every
// name this start could pick, a second before to half a minute after now, is taken first.)
void ToolsShellUndoKeptLinksTest::aKeptNameThatIsTakenLeavesTheRunAsItIs()
{
    Cache cache;
    const QString r0 = root(cache);
    write(r0 + QStringLiteral("/run-dead07/pictures/one.picture"), "cover");
    const QDateTime now = QDateTime::currentDateTime();
    QStringList taken;
    for (int second = -1; second <= 30; ++second) {
        const QString name = QStringLiteral("kept-")
            + now.addSecs(second).toString(QStringLiteral("yyyyMMdd-HHmmss"))
            + QStringLiteral("-dead07");
        QVERIFY(QDir().mkpath(r0 + QLatin1Char('/') + name));
        taken.append(name);
    }
    Rig r;
    NEED_UNDO(r);
    QCOMPARE(bytesOf(r0 + QStringLiteral("/run-dead07/pictures/one.picture")), QByteArray("cover"));
    for (const QString &name : taken)
        QCOMPARE(listing(r0 + QLatin1Char('/') + name), QStringList());
}

QTEST_MAIN(ToolsShellUndoKeptLinksTest)
#include "tst_ui_toolsshell_undokept_links.moc"
