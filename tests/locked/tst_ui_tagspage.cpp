// LOCKED ACCEPTANCE TEST (ID3V1-PREF: the Tags page, its installer, and the window's saves reading the
// setting). Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-ID3V1-PREF). Fixture: tags/basic.mp3 has no ID3v1 tag.
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "preferences/preferencesdialog.h"
#include "preferences/tagspage.h"
#include "shell/libraryshell.h"
#include "shell/tagspreferences.h"
#include "shell/toolsshell.h"
#include "tags/tagreader.h"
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

const QString kKey = QStringLiteral("tags/writeId3v1");

bool trailer(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() < 128)
        return false;
    f.seek(f.size() - 128);
    return f.read(3) == "TAG";
}

struct Rig {
    QTemporaryDir dir;
    QString a, b;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    QDateTime now = QDateTime(QDate(2026, 12, 17), QTime(12, 0), QTimeZone::UTC);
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
        a = put("tags/basic.mp3", "music/a.mp3");
        b = put("tags/basic.mp3", "music/b.mp3");
        for (const QString &p : { a, b })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        lib = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        tools = std::make_unique<ToolsShell>(&window, &actions, library.get(), lib.get(), &settings, [this](QDialog *dialog) {
            if (work)
                work(dialog);
        });
        installTagsPreferences(tools.get(), &settings);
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
        QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
        return target;
    }
    void retitle(const QString &path)
    {
        lib->trackList()->selectTracks({ library->trackByPath(path)->id });
        const QString was = readTags(path).tags.first(s(u"Title"));
        QVERIFY(was.size() >= 2);
        work = [was](QDialog *dialog) {
            auto *tool = qobject_cast<TagToolDialog *>(dialog);
            QVERIFY(tool);
            QVERIFY(qobject_cast<SearchReplacePanel *>(tool->panel()));
            auto *field = tool->findChild<QComboBox *>(s(u"fieldCombo"));
            QVERIFY(field);
            const int title = field->findText(s(u"Title"));
            QVERIFY(title >= 0);
            field->setCurrentIndex(title);
            tool->findChild<QLineEdit *>(s(u"findEdit"))->setText(was.left(2));
            tool->findChild<QLineEdit *>(s(u"replaceEdit"))->setText(s(u"Zq"));
            tool->apply();
        };
        QAction *action = actions.action(s(u"tools.tagging.searchReplace"));
        QVERIFY(action);
        action->trigger();
        QVERIFY(readTags(path).tags.first(s(u"Title")).startsWith(s(u"Zq")));
    }
};

}

class TagsPageTest : public QObject {
    Q_OBJECT
private slots:
    void onWhenTheSettingIsAbsent();
    void offIsStoredAndLoaded();
    void thePageComesAfterTheShellsOwn();
    void theWindowsSaveFollowsTheSetting();
    void aChangeHoldsForTheNextSaveWithNoRestart();
};

void TagsPageTest::onWhenTheSettingIsAbsent()
{
    QTemporaryDir dir;
    QSettings settings(dir.filePath(s(u"s.ini")), QSettings::IniFormat);
    TagsPage page(&settings);
    page.load();
    QCOMPARE(page.title(), s(u"Tags"));
    auto *box = page.findChild<QCheckBox *>(s(u"writeId3v1Box"));
    QVERIFY(box);
    QVERIFY(box->isChecked());
    QVERIFY(!page.isModified());
    QVERIFY(page.apply().isEmpty());
}

void TagsPageTest::offIsStoredAndLoaded()
{
    QTemporaryDir dir;
    QSettings settings(dir.filePath(s(u"s.ini")), QSettings::IniFormat);
    {
        TagsPage page(&settings);
        page.load();
        auto *box = page.findChild<QCheckBox *>(s(u"writeId3v1Box"));
        QVERIFY(box);
        box->setChecked(false);
        QVERIFY(page.isModified());
        QVERIFY(page.apply().isEmpty());
        QVERIFY(!page.isModified());
    }
    QCOMPARE(settings.value(kKey).toBool(), false);
    TagsPage again(&settings);
    again.load();
    QVERIFY(!again.findChild<QCheckBox *>(s(u"writeId3v1Box"))->isChecked());
}

void TagsPageTest::thePageComesAfterTheShellsOwn()
{
    // The dialog lives only while it is presented, so what it holds is read here, inside.
    Rig r;
    QStringList pages;
    bool seen = false;
    r.work = [&](QDialog *dialog) {
        auto *prefs = qobject_cast<PreferencesDialog *>(dialog);
        if (!prefs)
            return;
        seen = true;
        pages = prefs->pages();
    };
    QAction *open = r.actions.action(s(u"edit.preferences"));
    QVERIFY(open);
    open->trigger();
    QVERIFY(seen);
    QCOMPARE(pages, QStringList({ s(u"Hotkeys"), s(u"Tags") }));
}

void TagsPageTest::theWindowsSaveFollowsTheSetting()
{
    Rig r;
    r.settings.setValue(kKey, false);
    r.retitle(r.a);
    QVERIFY2(!trailer(r.a), "the window's save added an ID3v1 tag with the setting off");
    r.settings.remove(kKey); // absent: on
    r.retitle(r.b);
    QVERIFY(trailer(r.b));
}

void TagsPageTest::aChangeHoldsForTheNextSaveWithNoRestart()
{
    // Applied through the page, with the shell already made: the next save follows it.
    Rig r;
    r.retitle(r.a);
    QVERIFY(trailer(r.a));
    {
        TagsPage page(&r.settings);
        page.load();
        auto *box = page.findChild<QCheckBox *>(s(u"writeId3v1Box"));
        QVERIFY(box);
        box->setChecked(false);
        QVERIFY(page.apply().isEmpty());
    }
    r.retitle(r.b);
    QVERIFY(!trailer(r.b));
}

QTEST_MAIN(TagsPageTest)
#include "tst_ui_tagspage.moc"
