// LOCKED ACCEPTANCE TEST (N-5b: PS-REMOTE with a backend that plays remote). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (PS-REMOTE as N-5b words it, RM-PLAY). With a backend that plays remote,
// a play request plays the list as given, remote rows and local. tst_ui_playbackshell_remote's rows stand for
// a backend that does not.
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "playlists/playliststore.h"
#include "playback/remotesource.h"
#include "remote/remote.h"
#include "tags/tagreader.h"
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
    bool playsRemote() const override { return true; }
    void fail(const QString &words) { emit failed(words); } // (round 2)
};

// (round 2) A catalogue of one song, s1, with basic.flac's tags.
class OneSong : public RemoteSource {
public:
    ReadResult held;
    QString open(const QString &, QString *) override { return {}; }
    QString failure(const QString &) const override { return {}; }
    void release(const QString &) override { }
    void prefetch(const QString &) override { }
    ReadResult tags(const QString &path) const override
    {
        return path == remote::songUri(QStringLiteral("n1"), QStringLiteral("s1")) ? held : ReadResult { };
    }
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

class PlaybackShellRemoteN5bTest : public QObject {
    Q_OBJECT
private slots:
    void aRemoteRowPlaysTheListAsGiven();
    void aLocalRowPlaysTheListAsGivenToo();
    void aRemoteSongIsNamedByItsCatalogueTitle();
    void aRemoteSongIsNeverNamedByItsId();
};

void PlaybackShellRemoteN5bTest::aRemoteRowPlaysTheListAsGiven()
{
    // PS-REMOTE (N-5b): from a remote row, the queue takes the list as given and the remote row is loaded.
    Rig r;
    const QStringList list { r.uri(u"s1"), r.a, r.uri(u"s2") };
    emit r.lib->playRequested(list, 0);
    QTRY_COMPARE(r.play->queue()->currentPath(), r.uri(u"s1"));
    QCOMPARE(r.queued(), list);
    QTRY_VERIFY(r.tape.log.contains(QStringLiteral("load ") + r.uri(u"s1")));
    QVERIFY(r.play->lastMessage() != s(u"Navidrome songs cannot be played yet."));
}

void PlaybackShellRemoteN5bTest::aLocalRowPlaysTheListAsGivenToo()
{
    // PS-REMOTE (N-5b): from a local row of a mixed list, the remote rows stay in the queue, in their places.
    Rig r;
    const QStringList list { r.uri(u"s1"), r.a, r.uri(u"s2"), r.b };
    emit r.lib->playRequested(list, 1);
    QTRY_COMPARE(r.play->queue()->currentPath(), r.a);
    QCOMPARE(r.queued(), list);
    QTRY_VERIFY(r.tape.log.contains(QStringLiteral("load ") + r.a));
}

void PlaybackShellRemoteN5bTest::aRemoteSongIsNamedByItsCatalogueTitle()
{
    // PS-TITLE, PS-ERROR (round 2): a remote song is named as its catalogue holds it, "Artist - Title", in the
    // bar and in the words of a failure.
    Rig r;
    OneSong source;
    source.held = readTags(r.a);
    QCOMPARE(source.held.status, ReadResult::Status::Ok);
    const QString title = source.held.tags.first(QStringLiteral("Title"));
    const QString artist = source.held.tags.joined(QStringLiteral("Artist"));
    QVERIFY(!title.isEmpty() && !artist.isEmpty());
    r.play->setRemoteSource(&source);
    QCOMPARE(r.play->titleFor(r.uri(u"s1")), artist + s(u" - ") + title);
    emit r.lib->playRequested({ r.uri(u"s1") }, 0);
    QTRY_VERIFY(r.tape.log.contains(QStringLiteral("load ") + r.uri(u"s1")));
    r.tape.fail(s(u"The server could not be reached."));
    QTRY_COMPARE(r.play->lastMessage(),
        s(u"Cannot play ") + artist + s(u" - ") + title + s(u": The server could not be reached."));
}

void PlaybackShellRemoteN5bTest::aRemoteSongIsNeverNamedByItsId()
{
    // PS-ERROR (round 2): a song the catalogue does not name is "a Navidrome song", never its id.
    Rig r;
    OneSong source;
    r.play->setRemoteSource(&source);
    emit r.lib->playRequested({ r.uri(u"zq9") }, 0);
    QTRY_VERIFY(r.tape.log.contains(QStringLiteral("load ") + r.uri(u"zq9")));
    r.tape.fail(s(u"The song is no longer on the server."));
    QTRY_COMPARE(r.play->lastMessage(), s(u"Cannot play a Navidrome song: The song is no longer on the server."));
    QVERIFY(r.play->titleFor(r.uri(u"zq9")).isEmpty());
}

QTEST_MAIN(PlaybackShellRemoteN5bTest)
#include "tst_ui_playbackshell_remote_n5b.moc"
