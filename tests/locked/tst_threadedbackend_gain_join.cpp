// LOCKED ACCEPTANCE TEST (G-2 round 2: a track's gain sent before the caller saw a join does not reach
// the file after it; and a load or a stop starts the audio side's join count again, K11). Written by the
// reviewer of fix-g2 and taken by the planner as it was proved (logs/review-g2-r1/proposed/); the last
// two rows are the planner's, for the review's K11. The builder makes these pass by changing src/, never
// by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/player.md X-VOLUME ("setGain with the playing track's factor"), audio-thread.md
// AT-JOIN (the seek rule, widened to setGain), design-13 §8 change 5 (on `advanced` the player sends the
// volume and gain again). On fix-g2 7d87d02 a setGain the player sent for A while the audio thread had
// already joined B lands on B: measured end to end with the window thread busy for 15 ms at the join and
// one volume change, B played at A's factor until the player handled `advanced` (logs/probe-pbr-busy.log).
// Same rig as tst_threadedbackend_next.cpp; ordered by posted events, not a clock.
#include <QMutex>
#include <QSignalSpy>
#include <QtTest>

#include <atomic>

#include "playback/threadedbackend.h"

using namespace linuxbee;

namespace {

class Inner : public AudioBackend {
    Q_OBJECT
public:
    void load(const QString &path) override { note(QStringLiteral("load ") + path); }
    void play() override { note(QStringLiteral("play")); }
    void pause() override { note(QStringLiteral("pause")); }
    void stop() override { note(QStringLiteral("stop")); }
    void seek(qint64 ms) override { note(QStringLiteral("seek %1").arg(ms)); }
    void setVolume(double linear) override { note(QStringLiteral("volume %1").arg(linear)); }
    void setNext(const QString &path, double gain, quint64 token) override
    {
        note(QStringLiteral("next %1 %2 %3").arg(path).arg(gain).arg(token));
    }
    void clearNext() override { note(QStringLiteral("clear")); }
    void setGain(double gain) override { note(QStringLiteral("gain %1").arg(gain)); }
    void setNextGain(double gain) override { note(QStringLiteral("nextgain %1").arg(gain)); }
    void join(quint64 token) { emit advanced(token); }
    QStringList calls() const
    {
        QMutexLocker l(&m_lock);
        return m_calls;
    }

private:
    void note(const QString &call)
    {
        QMutexLocker l(&m_lock);
        m_calls.append(call);
    }
    mutable QMutex m_lock;
    QStringList m_calls;
};

std::atomic<Inner *> g_inner { nullptr };

struct Rig {
    ThreadedAudioBackend backend { [] {
        auto *inner = new Inner;
        g_inner = inner;
        return inner;
    } };
    Rig() { QTRY_VERIFY(g_inner.load() != nullptr); }
    ~Rig() { g_inner = nullptr; }
    Inner *inner() const { return g_inner.load(); }
    template<typename F>
    void onAudio(F f)
    {
        Inner *i = inner();
        QMetaObject::invokeMethod(i, [i, f] { f(i); }, Qt::QueuedConnection);
    }
};

}

class ThreadedBackendGainJoinTest : public QObject {
    Q_OBJECT
private slots:
    void aGainSentBeforeTheJoinWasSeenIsDropped();
    void aGainWithNoJoinGoesAcross();
    void aGainAfterALoadGoesAcross();
    void aSeekAfterAJoinAndALoadGoesAcross();
    void aSeekAfterAJoinAndAStopGoesAcross();
};

void ThreadedBackendGainJoinTest::aGainSentBeforeTheJoinWasSeenIsDropped()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    r.backend.setVolume(0.6); // the user's volume: for whatever sounds, it goes across
    r.backend.setGain(0.25); // a.flac's factor, sent before this side saw the join: b.flac plays over there
    QTRY_COMPARE(advanced.count(), 1);
    r.backend.setGain(0.5); // sent after: b.flac's own
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("gain 0.5")));
    QVERIFY(r.inner()->calls().contains(QStringLiteral("volume 0.6")));
    QVERIFY2(!r.inner()->calls().contains(QStringLiteral("gain 0.25")), qPrintable(r.inner()->calls().join(QLatin1Char(','))));
}

void ThreadedBackendGainJoinTest::aGainWithNoJoinGoesAcross()
{
    Rig r;
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.backend.setGain(0.3);
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("gain 0.3")));
}

void ThreadedBackendGainJoinTest::aGainAfterALoadGoesAcross()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    QTRY_COMPARE(advanced.count(), 1);
    r.backend.load(QStringLiteral("/m/c.flac")); // both counts start again
    r.backend.setGain(0.125);
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("gain 0.125")));
}

void ThreadedBackendGainJoinTest::aSeekAfterAJoinAndALoadGoesAcross()
{
    // K11 (the review of G-2): a load starts the audio side's join count again, as it does the caller's,
    // so a seek for the new file is not taken for one sent before a join.
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    QTRY_COMPARE(advanced.count(), 1);
    r.backend.load(QStringLiteral("/m/c.flac"));
    r.backend.seek(400);
    QTRY_VERIFY2(r.inner()->calls().contains(QStringLiteral("seek 400")), qPrintable(r.inner()->calls().join(QLatin1Char(','))));
}

void ThreadedBackendGainJoinTest::aSeekAfterAJoinAndAStopGoesAcross()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    QTRY_COMPARE(advanced.count(), 1);
    r.backend.stop(); // the stop alone starts both counts again: no load between
    r.backend.seek(900);
    QTRY_VERIFY2(r.inner()->calls().contains(QStringLiteral("seek 900")), qPrintable(r.inner()->calls().join(QLatin1Char(','))));
}

QTEST_MAIN(ThreadedBackendGainJoinTest)
#include "tst_threadedbackend_gain_join.moc"
