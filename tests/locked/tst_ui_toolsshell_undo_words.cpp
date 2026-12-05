// LOCKED ACCEPTANCE TEST (LOCK-WHOLE: Edit > Undo names the first file it could not put back, and
// why, where Undo's write gave words). Written by the planner, on the rig of
// tst_ui_toolsshell_undo_keep.cpp, not by the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: TS-UNDO step 3 in docs/spec/tools-shell.md; Outcome words in tag-undo.md.
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest>
#include <sys/stat.h>
#include <fcntl.h>
#include <QtEndian>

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

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

QByteArray chunkOf(const QByteArray &id, const QByteArray &content)
{
    QByteArray out = id + le32(quint32(content.size())) + content;
    if (content.size() & 1)
        out += '\0';
    return out;
}

// fmt, bext, an INFO chunk, data, JUNK: basic.wav's fmt and data chunks.
QByteArray broadcastWav()
{
    QFile f(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.wav"));
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    const QByteArray wav = f.readAll();
    QByteArray fmt;
    QByteArray data;
    qsizetype at = 12;
    while (at + 8 <= wav.size()) {
        const quint32 n = qFromLittleEndian<quint32>(wav.constData() + at + 4);
        const qsizetype next = qMin(wav.size(), at + 8 + qsizetype(n) + qsizetype(n & 1u));
        if (wav.mid(at, 4) == "fmt ")
            fmt = wav.mid(at, next - at);
        else if (wav.mid(at, 4) == "data")
            data = wav.mid(at, next - at);
        at = next;
    }
    QByteArray infoBody = QByteArray("INFO") + chunkOf("INAM", QByteArray("info title") + '\0');
    const QByteArray body = fmt
        + chunkOf("bext", QByteArray("a recorder's description").leftJustified(602, '\0'))
        + QByteArray("LIST") + le32(quint32(infoBody.size())) + infoBody + data
        + chunkOf("JUNK", QByteArray(602, 'j'));
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

}

class ToolsShellUndoWordsTest : public QObject {
    Q_OBJECT
private slots:
    void undoNamesTheFileItCouldNotPutBackAndWhy();
};

void ToolsShellUndoWordsTest::undoNamesTheFileItCouldNotPutBackAndWhy()
{
    Rig r;
    const QString w = r.made(QStringLiteral("music2")) + QStringLiteral("/w.wav");
    {
        QFile f(w);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QVERIFY(f.write(broadcastWav()) > 0);
    }
    QVERIFY(r.library->addFile(w, QStringLiteral("Music"), r.now) != 0);
    TagUndo *undo = r.tools->tagUndo();
    undo->begin(s(u"Edit Tags"));
    TagChanges c;
    c.fields.insert(QStringLiteral("Title"), { s(u"a new title") });
    QCOMPARE(int(undo->write(w, c).status), int(WriteResult::Status::Ok));
    undo->end();
    // The file changes in place: its JUNK chunk becomes a second bext, size and time put back.
    struct stat info { };
    QCOMPARE(::stat(QFile::encodeName(w).constData(), &info), 0);
    QByteArray bytes;
    {
        QFile f(w);
        QVERIFY(f.open(QIODevice::ReadOnly));
        bytes = f.readAll();
    }
    const qsizetype at = bytes.indexOf("JUNK");
    QVERIFY(at > 0);
    {
        QFile f(w);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.seek(at));
        QCOMPARE(f.write("bext", 4), qint64(4));
    }
    const struct timespec times[2] = { info.st_atim, info.st_mtim };
    QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(w).constData(), times, 0), 0);
    r.run(u"edit.undo");
    const QString said = r.tools->lastMessage();
    const QString lead
        = s(u"Undid Edit Tags: 0 files put back; 1 could not be put back (Undo tries again): w.wav (Undo is not made: ");
    QVERIFY2(said.startsWith(lead), qPrintable(said));
    QVERIFY2(said.endsWith(QLatin1Char(')')), qPrintable(said));
}

QTEST_MAIN(ToolsShellUndoWordsTest)
#include "tst_ui_toolsshell_undo_words.moc"
