// LOCKED ACCEPTANCE TEST (N-5c: a remote song as the desktop sees it). Written by the planner, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-SHOW, N-5c) and docs/spec/desktop-mpris.md (MP-METADATA). The rig is
// tst_ui_backgroundshell's (its own message bus), with a backend that plays remote and a one-song catalogue.
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusVariant>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest>

#include "actions/actionregistry.h"
#include "desktop/mprisservice.h"
#include "library/foldermonitor.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "shell/backgroundshell.h"
#include "shell/libraryshell.h"
#include "playback/remotesource.h"
#include "remote/remote.h"
#include "shell/playbackshell.h"
#include "tags/tagreader.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

const QString kService = QStringLiteral("org.mpris.MediaPlayer2.linuxbee");
const QString kPath = QStringLiteral("/org/mpris/MediaPlayer2");
const int kSettle = 120;
const int kPatience = 6000;

class Tape : public AudioBackend {
    Q_OBJECT
public:
    void load(const QString &) override { }
    void play() override { }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    bool playsRemote() const override { return true; } // (N-5c)
};

// A catalogue that names one song, s1, with basic.flac's tags.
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

struct Bus {
    QProcess daemon;
    QString address;
    bool start()
    {
        daemon.start(QStringLiteral("dbus-daemon"),
            { QStringLiteral("--session"), QStringLiteral("--nofork"), QStringLiteral("--print-address") });
        if (!daemon.waitForStarted(5000) || !daemon.waitForReadyRead(5000))
            return false;
        address = QString::fromLocal8Bit(daemon.readLine()).trimmed();
        return !address.isEmpty();
    }
    ~Bus()
    {
        daemon.kill();
        daemon.waitForFinished(3000);
    }
};
Bus *gBus = nullptr;
int gConnections = 0;

struct Rig {
    QTemporaryDir dir;
    QString a, inbox;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    ActionRegistry actions;
    MainWindow window;
    Tape tape;
    QDateTime now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    int quits = 0;
    QString serverName, clientName;
    QDBusConnection server { QString() };
    QDBusConnection client { QString() };
    std::unique_ptr<LibraryShell> lib;
    std::unique_ptr<PlaybackShell> play;
    std::unique_ptr<BackgroundShell> background;
    OneSong source;

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        inbox = made(QStringLiteral("inbox"));
        a = put("basic.flac", "music/a.flac");
        if (library->addFile(a, QStringLiteral("Music"), now) == 0)
            QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
        // Planted values are text, as stored values are when a later run reads them.
        settings.setValue(QStringLiteral("library/settleMs"), QString::number(kSettle));
        lib = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, ShellHooks { });
        play = std::make_unique<PlaybackShell>(&window, &actions, library.get(), lib.get(), &tape, &settings, [this] { return now; });
        source.held = readTags(a);
        play->setRemoteSource(&source);
        serverName = QStringLiteral("lb-mr-server-%1").arg(++gConnections);
        clientName = QStringLiteral("lb-mr-client-%1").arg(gConnections);
        server = QDBusConnection::connectToBus(gBus->address, serverName);
        client = QDBusConnection::connectToBus(gBus->address, clientName);
    }
    ~Rig()
    {
        background.reset();
        QDBusConnection::disconnectFromBus(serverName);
        QDBusConnection::disconnectFromBus(clientName);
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
    void start(const QDBusConnection &bus)
    {
        BackgroundShell::Hooks hooks;
        hooks.now = [this] { return now; };
        hooks.quit = [this] { ++quits; };
        background = std::make_unique<BackgroundShell>(&window, library.get(), play.get(), &settings, hooks, bus);
    }
    void start() { start(server); }
    bool ready() const { return background && background->mpris() && background->monitor(); }
    int patience() const { return ready() && background->monitor()->settleMs() == kSettle ? kPatience : 60; }
    QDBusMessage ask(const QString &interface, const QString &method, const QVariantList &arguments = { })
    {
        QDBusMessage m = QDBusMessage::createMethodCall(kService, kPath, interface, method);
        m.setArguments(arguments);
        QDBusPendingCall pending = client.asyncCall(m, 4000);
        QDBusPendingCallWatcher watcher(pending);
        QSignalSpy done(&watcher, &QDBusPendingCallWatcher::finished);
        if (!pending.isFinished())
            done.wait(5000);
        return pending.reply();
    }
    QVariantMap metadata()
    {
        const QDBusMessage reply = ask(QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"),
            { QStringLiteral("org.mpris.MediaPlayer2.Player"), QStringLiteral("Metadata") });
        if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
            return { };
        const QVariant v = reply.arguments().at(0).value<QDBusVariant>().variant();
        return v.canConvert<QDBusArgument>() ? qdbus_cast<QVariantMap>(v.value<QDBusArgument>()) : v.toMap();
    }
};

#define NEED_PARTS(r) \
    do { \
        if (!(r).ready()) \
            QFAIL("the shell has not built its MPRIS service and folder monitor"); \
    } while (false)

}

class MprisRemoteTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanupTestCase();
    void aRemoteSongIsDescribedFromItsCatalogue();
    void anUnnamedRemoteSongIsANavidromeSong();
    void aLocalSongKeepsItsFileUrl();
};

void MprisRemoteTest::initTestCase()
{
    gBus = new Bus;
    QVERIFY2(gBus->start(), "dbus-daemon is required for this test and did not start");
}

void MprisRemoteTest::cleanupTestCase()
{
    delete gBus;
    gBus = nullptr;
}

namespace {

// No value of the map is a file URL, and none holds the song's id.
QString fileLike(const QVariantMap &map, const QString &id)
{
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        const QString text = it.value().toString() + it.value().toStringList().join(u' ');
        if (text.startsWith(QLatin1String("file:")) || text.contains(id))
            return it.key() + QStringLiteral(" = ") + text;
    }
    return {};
}

}

void MprisRemoteTest::aRemoteSongIsDescribedFromItsCatalogue()
{
    // MP-METADATA (N-5c): a remote song has no xesam:url (it is no file), and its title, artists and album come
    // from its catalogue (the playback shell's source), as a library file's come from the library.
    Rig r;
    r.start();
    NEED_PARTS(r);
    r.play->queue()->playNow({ remote::songUri(s(u"n1"), s(u"s1")) }, 0);
    QTRY_VERIFY(!r.background->mpris()->metadata().value(s(u"xesam:title")).toString().isEmpty());
    const QVariantMap map = r.background->mpris()->metadata();
    QVERIFY2(!map.contains(s(u"xesam:url")), qPrintable(map.value(s(u"xesam:url")).toString()));
    QCOMPARE(map.value(s(u"xesam:title")).toString(), r.source.held.tags.first(s(u"Title")));
    QCOMPARE(map.value(s(u"xesam:artist")).toStringList(), r.source.held.tags.fields.value(s(u"Artist")));
    QCOMPARE(map.value(s(u"xesam:album")).toString(), r.source.held.tags.first(s(u"Album")));
    const QString bad = fileLike(map, s(u"/song/s1"));
    QVERIFY2(bad.isEmpty(), qPrintable(bad));
}

void MprisRemoteTest::anUnnamedRemoteSongIsANavidromeSong()
{
    // MP-METADATA (N-5c): a song the catalogue does not name is "Navidrome song", never its id, and has no url.
    Rig r;
    r.start();
    NEED_PARTS(r);
    r.play->queue()->playNow({ remote::songUri(s(u"n1"), s(u"zq9.flac")) }, 0);
    QTRY_COMPARE(r.background->mpris()->metadata().value(s(u"xesam:title")).toString(), s(u"Navidrome song"));
    const QVariantMap map = r.background->mpris()->metadata();
    QVERIFY(!map.contains(s(u"xesam:url")));
    const QString bad = fileLike(map, s(u"zq9"));
    QVERIFY2(bad.isEmpty(), qPrintable(bad));
}

void MprisRemoteTest::aLocalSongKeepsItsFileUrl()
{
    // MP-METADATA: the rule is a remote song's only; a library file keeps its file URL.
    Rig r;
    r.start();
    NEED_PARTS(r);
    r.play->queue()->playNow({ r.a }, 0);
    QTRY_VERIFY(r.background->mpris()->metadata().value(s(u"xesam:url")).toString().startsWith(s(u"file://")));
}

QTEST_MAIN(MprisRemoteTest)
#include "tst_ui_mpris_remote.moc"
