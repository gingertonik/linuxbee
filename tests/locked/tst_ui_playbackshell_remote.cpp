// LOCKED ACCEPTANCE TEST (N4-LOCKS: PS-REMOTE, until N-5 nothing is played from a remote row). Written by
// the planner, from the N-4 review's finding (Return or a double-click on a remote row played the list,
// though the play commands are off). The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (PS-REMOTE). Every gesture that plays from a list (the track list's
// Return and double-click, the album view's) reaches the playback shell as LibraryShell::playRequested; the
// rows send that request as those gestures do. N-5 replaces these rows.
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "remote/remote.h"
#include "shell/libraryshell.h"
#include "shell/playbackshell.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QStringList log;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &path, double, quint64) override { log.append(QStringLiteral("next ") + path); }
};

struct Rig {
    QTemporaryDir dir;
    QString a, b;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    Tape tape;
    QDateTime now = QDateTime(QDate(2026, 12, 18), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<LibraryShell> lib;
    std::unique_ptr<PlaybackShell> play;

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        a = put("basic.flac", "music/a.flac");
        b = put("basic.ogg", "music/b.ogg");
        for (const QString &p : { a, b })
            if (library->addFile(p, QStringLiteral("Music"), now) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        lib = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        play = std::make_unique<PlaybackShell>(&window, &actions, library.get(), lib.get(), &tape, &settings, [this] { return now; });
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    QString put(const char *from, const char *to)
    {
        const QString target = dir.path() + QLatin1Char('/') + QLatin1String(to);
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA) + QStringLiteral("/tags/") + QLatin1String(from), target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        return target;
    }
    QStringList queued() const
    {
        QStringList out;
        for (const PlayQueue::Entry &e : play->queue()->entries())
            out.append(e.path);
        return out;
    }
    QString uri(const char16_t *song) { return remote::songUri(s(u"n1"), s(song)); }
};

}

class PlaybackShellRemoteTest : public QObject {
    Q_OBJECT
private slots:
    void aRemoteRowPlaysNothing();
    void aLocalRowPlaysTheLocalOnes();
};

void PlaybackShellRemoteTest::aRemoteRowPlaysNothing()
{
    // PS-REMOTE: the queue and the player are left as they were, and the bar says why.
    Rig r;
    emit r.lib->playRequested({ r.a, r.b }, 0);
    QTRY_COMPARE(r.play->queue()->currentPath(), r.a);
    r.tape.log.clear();
    emit r.lib->playRequested({ r.uri(u"s1"), r.a, r.uri(u"s2") }, 0);
    QTest::qWait(100);
    QCOMPARE(r.queued(), QStringList({ r.a, r.b }));
    QCOMPARE(r.play->queue()->currentPath(), r.a);
    QCOMPARE(r.tape.log, QStringList());
    QCOMPARE(r.play->lastMessage(), s(u"Navidrome songs cannot be played yet."));
    // A list of remote rows only, from its last row: the same.
    emit r.lib->playRequested({ r.uri(u"s1"), r.uri(u"s2") }, 1);
    QTest::qWait(100);
    QCOMPARE(r.queued(), QStringList({ r.a, r.b }));
    QCOMPARE(r.tape.log, QStringList());
}

void PlaybackShellRemoteTest::aLocalRowPlaysTheLocalOnes()
{
    // PS-REMOTE: from a local row of a mixed list (Playing Tracks), the queue takes the list's local rows, in
    // their order, and plays the chosen one; no remote path is queued or given to the backend.
    Rig r;
    emit r.lib->playRequested({ r.uri(u"s1"), r.a, r.uri(u"s2"), r.b, r.uri(u"s3") }, 3);
    QTRY_COMPARE(r.play->queue()->currentPath(), r.b);
    QCOMPARE(r.queued(), QStringList({ r.a, r.b }));
    QVERIFY(r.tape.log.contains(QStringLiteral("load ") + r.b));
    for (const QString &line : r.tape.log)
        QVERIFY2(!remote::claimsRemote(line.section(u' ', 1)), qPrintable(line));
}

QTEST_MAIN(PlaybackShellRemoteTest)
#include "tst_ui_playbackshell_remote.moc"
