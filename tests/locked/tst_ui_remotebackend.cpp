// LOCKED ACCEPTANCE TEST (N-5b: the window's real backend plays remote). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAY) and docs/spec/audio-thread.md (AT-REMOTE). The window's
// backend is a ThreadedAudioBackend over what makeDeviceBackendWith makes (main.cpp). The proof of N-5b found
// that chain answering playsRemote() false, so the window's player and shell would have refused every remote
// song whatever the engine could do; no other row saw it.
#include <QSignalSpy>
#include <QtTest>

#include "audio/devicebackend.h"
#include "playback/playqueue.h"
#include "playback/player.h"
#include "playback/remotesource.h"
#include "playback/threadedbackend.h"
#include "remote/remote.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// A source that holds no song: every remote path is "not in the catalogue". Enough to tell the engine's
// failure (the path reached it) from the player's own refusal (it did not).
class EmptySource : public RemoteSource {
public:
    QString open(const QString &, QString *error) override
    {
        if (error)
            *error = QStringLiteral("The server could not be reached.");
        return {};
    }
    QString failure(const QString &) const override { return {}; }
    void release(const QString &) override { }
    void prefetch(const QString &) override { }
    ReadResult tags(const QString &) const override { return {}; }
};

}

class RemoteBackendTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("QT_QPA_PLATFORM", "offscreen"); }
    void theWindowsBackendPlaysRemoteWithASource();
    void withoutASourceItDoesNot();
    void aRemoteSongReachesTheEngine();
};

void RemoteBackendTest::theWindowsBackendPlaysRemoteWithASource()
{
    // AT-REMOTE, RM-PLAY: the threaded backend answers what its engine, made on the audio thread, answers.
    EmptySource source;
    ThreadedAudioBackend backend([&source] { return ui::makeDeviceBackendWith(&source); });
    QTRY_VERIFY_WITH_TIMEOUT(backend.playsRemote(), 5000);
}

void RemoteBackendTest::withoutASourceItDoesNot()
{
    // AT-REMOTE: over the plain maker, or the new one with no source, it does not.
    ThreadedAudioBackend plain([] { return ui::makeDeviceBackend(); });
    ThreadedAudioBackend none([] { return ui::makeDeviceBackendWith(nullptr); });
    QTest::qWait(500); // both are made by now
    QVERIFY(!plain.playsRemote());
    QVERIFY(!none.playsRemote());
}

void RemoteBackendTest::aRemoteSongReachesTheEngine()
{
    // RM-READ (N-5b), RM-PLAY: through the window's chain, the player hands a remote path to the engine. The
    // failure is the engine's ("not in the catalogue": the source holds nothing), not the player's own refusal.
    EmptySource source;
    ThreadedAudioBackend backend([&source] { return ui::makeDeviceBackendWith(&source); });
    QTRY_VERIFY_WITH_TIMEOUT(backend.playsRemote(), 5000);
    PlayQueue queue;
    Player player(&queue, &backend);
    QSignalSpy errors(&player, &Player::playbackError);
    queue.playNow({ remote::songUri(s(u"n1"), s(u"s1")) }, 0);
    QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 10000);
    QCOMPARE(errors.first().at(1).toString(), s(u"The song is not in Navidrome's catalogue."));
}

QTEST_MAIN(RemoteBackendTest)
#include "tst_ui_remotebackend.moc"
