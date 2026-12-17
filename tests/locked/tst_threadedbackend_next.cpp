// LOCKED ACCEPTANCE TEST (G-2, the audio thread: the next file's calls go across, advanced comes back,
// and a seek the caller sent before it saw a join does not reach the next file). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-thread.md (AT-NEXT, AT-JOIN, AT-STALE). Design: logs/design-13-gapless.md
// §8, change 3. The inner backend here writes down what it is told, on the audio thread, and reports
// what the test makes it report. The order of things is the order of posted events, not a clock: no
// row is timed.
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

    // Reports, made on the audio thread at the test's asking.
    void join(quint64 token) { emit advanced(token); }
    void at(qint64 ms) { emit positionChanged(ms); }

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
    // Runs on the audio thread, after every call already posted there.
    template<typename F>
    void onAudio(F f)
    {
        Inner *i = inner();
        QMetaObject::invokeMethod(i, [i, f] { f(i); }, Qt::QueuedConnection);
    }
};

}

class ThreadedBackendNextTest : public QObject {
    Q_OBJECT
private slots:
    void theNextFilesCallsGoAcross();
    void advancedComesBack();
    void anAdvancedFromBeforeALoadIsDropped();
    void aSeekSentBeforeTheJoinWasSeenIsDropped();
    void aSeekWithNoJoinGoesAcross();
};

void ThreadedBackendNextTest::theNextFilesCallsGoAcross()
{
    Rig r;
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 0.5, 7);
    r.backend.setGain(0.25);
    r.backend.setNextGain(0.75);
    r.backend.clearNext();
    const QStringList expected { QStringLiteral("load /m/a.flac"), QStringLiteral("next /m/b.flac 0.5 7"),
        QStringLiteral("gain 0.25"), QStringLiteral("nextgain 0.75"), QStringLiteral("clear") };
    QTRY_COMPARE(r.inner()->calls(), expected); // AT-CALLS: in the order they were made
}

void ThreadedBackendNextTest::advancedComesBack()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 1.0, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    QTRY_COMPARE(advanced.count(), 1);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
}

void ThreadedBackendNextTest::anAdvancedFromBeforeALoadIsDropped()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 1.0, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    r.backend.load(QStringLiteral("/m/c.flac")); // before this thread has seen the join: it is stale
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("load /m/c.flac")));
    QTest::qWait(100);
    QCOMPARE(advanced.count(), 0); // AT-STALE
}

void ThreadedBackendNextTest::aSeekSentBeforeTheJoinWasSeenIsDropped()
{
    Rig r;
    QSignalSpy advanced(&r.backend, &AudioBackend::advanced);
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 1.0, 7);
    r.onAudio([](Inner *i) { i->join(7); });
    // Meant for a.flac: this thread has not seen the join yet. Over there it comes after the join, when
    // b.flac is the file playing, so it must not reach it.
    r.backend.seek(500);
    QTRY_COMPARE(advanced.count(), 1);
    r.backend.seek(700); // sent after the join was seen: it is b.flac's
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("seek 700")));
    QVERIFY2(!r.inner()->calls().contains(QStringLiteral("seek 500")), qPrintable(r.inner()->calls().join(QLatin1Char(','))));
}

void ThreadedBackendNextTest::aSeekWithNoJoinGoesAcross()
{
    Rig r;
    r.backend.load(QStringLiteral("/m/a.flac"));
    r.backend.setNext(QStringLiteral("/m/b.flac"), 1.0, 7);
    r.backend.seek(300);
    QTRY_VERIFY(r.inner()->calls().contains(QStringLiteral("seek 300")));
}

QTEST_MAIN(ThreadedBackendNextTest)
#include "tst_threadedbackend_next.moc"
