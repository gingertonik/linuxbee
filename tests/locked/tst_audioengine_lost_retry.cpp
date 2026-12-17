// LOCKED ACCEPTANCE TEST (G-1c round 2: a lost session is started again for a bounded time, in its own
// format, before the file fails). Written by the planner, not the builder. The builder makes these pass
// by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-LOST, as round 2 words it). The review of G-1c
// (logs/review-fix-g1c-review.md, needs-planner 1) found that a device taken away never healed: Qt still
// named the vanished device as the default when the engine restarted within milliseconds, the start was
// refused, and the file failed. It healed only when the restart came 0.5 s or more later. And two of its
// faults (a restart in the fallback format) passed the round-1 rows, since that stand-in took any format.
// The sink here records every start asked for, with its format and when; the test makes it refuse.
#include <QElapsedTimer>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

const PcmFormat kFormat { 44100, 2 };

struct Asked {
    PcmFormat format;
    qint64 atMs;
    bool taken;
};

class RefusingSink : public PcmSink {
public:
    qint64 capacity = 88200;
    qint64 queued = 0;
    bool running = false;
    bool dead = false; // the session has failed: it takes nothing and plays nothing
    int refuseNext = 0; // the next starts asked for are refused, this many
    bool refuseAll = false;
    bool onlyFallback = false; // takes 48000 Hz stereo only (a device that cannot play the file's rate)
    QList<Asked> asked;
    QList<QByteArray> sessions;
    QElapsedTimer clock;

    RefusingSink() { clock.start(); }
    bool start(const PcmFormat &f) override
    {
        bool take = !refuseAll && refuseNext <= 0;
        if (onlyFallback && !(f.sampleRate == 48000 && f.channels == 2))
            take = false;
        if (refuseNext > 0)
            --refuseNext;
        asked.append({ f, clock.elapsed(), take });
        if (!take)
            return false;
        running = true;
        dead = false;
        queued = 0;
        sessions.append(QByteArray());
        return true;
    }
    void stop() override
    {
        running = false;
        queued = 0;
    }
    void setPaused(bool) override { }
    qint64 bytesFree() const override { return running && !dead ? capacity - queued : 0; }
    qint64 write(const char *data, qint64 bytes) override
    {
        const qint64 take = std::min(bytes, bytesFree());
        if (take <= 0)
            return 0;
        sessions.last().append(data, take);
        queued += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    bool failed() const override { return running && dead; }
    bool moved() const override { return false; }
    void drain(qint64 bytes)
    {
        if (running && !dead)
            queued -= std::min(bytes, queued);
    }
    qint64 written() const
    {
        qint64 n = 0;
        for (const QByteArray &s : sessions)
            n += s.size();
        return n;
    }
    QByteArray all() const
    {
        QByteArray out;
        for (const QByteArray &s : sessions)
            out += s;
        return out;
    }
    int askedSince(int from) const { return int(asked.size()) - from; }
};

bool piece(const QString &path, qint64 from, qint64 to)
{
    return QProcess::execute(QStringLiteral("ffmpeg"),
               { QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
                   QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                   QStringLiteral("sine=frequency=441:sample_rate=44100:duration=10"), QStringLiteral("-ac"),
                   QStringLiteral("2"), QStringLiteral("-af"),
                   QStringLiteral("atrim=start_sample=%1:end_sample=%2").arg(from).arg(to), QStringLiteral("-c:a"),
                   QStringLiteral("flac"), path })
        == 0;
}

QByteArray decode(const QString &path)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), decodeArguments(path, 0, kFormat));
    p.waitForFinished(30000);
    return p.readAllStandardOutput();
}

template<typename F>
void drainUntil(RefusingSink &sink, F until, int ms = 20000)
{
    QElapsedTimer t;
    t.start();
    while (!until() && t.elapsed() < ms) {
        sink.drain(4400);
        QTest::qWait(5);
    }
}

bool allAskedTheFilesFormat(const RefusingSink &sink, int from)
{
    for (int i = from; i < sink.asked.size(); ++i)
        if (sink.asked.at(i).format.sampleRate != kFormat.sampleRate
            || sink.asked.at(i).format.channels != kFormat.channels)
            return false;
    return true;
}

}

class AudioEngineLostRetryTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aDeviceBackSoonGoesOn();
    void aDeviceGoneForGoodFailsAfterTheBound();
    void everyRestartAsksTheSessionsOwnFormat();
    void aPauseHoldsTheTries();

private:
    QTemporaryDir m_dir;
    QString a;
    QByteArray decA;
};

void AudioEngineLostRetryTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(QStringLiteral("a.flac"));
    QVERIFY(piece(a, 0, 123457));
    decA = decode(a);
    QCOMPARE(decA.size(), qsizetype(123457 * 8));
}

void AudioEngineLostRetryTest::aDeviceBackSoonGoesOn()
{
    // The device is away for three tries: the engine waits for it and goes on, nothing lost but the
    // dead session's queue, nothing decoded twice.
    RefusingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
    QVERIFY(sink.written() >= 2 * 88200);
    const int before = int(sink.asked.size());
    sink.refuseNext = 3;
    sink.dead = true;
    QTRY_COMPARE_WITH_TIMEOUT(sink.sessions.size(), 2, 5000);
    QCOMPARE(sink.askedSince(before), 4); // three refused, then taken
    QVERIFY(allAskedTheFilesFormat(sink, before));
    // AE-LOST: tries are 100 ms or more apart.
    const qint64 spread = sink.asked.last().atMs - sink.asked.at(before).atMs;
    QVERIFY2(spread >= 280, qPrintable(QStringLiteral("four tries in %1 ms").arg(spread)));
    drainUntil(sink, [&] { return ended.count() > 0; });
    QCOMPARE(ended.count(), 1);
    QCOMPARE(failed.count(), 0);
    QVERIFY2(sink.all() == decA, "the sessions together are not the file's decode");
}

void AudioEngineLostRetryTest::aDeviceGoneForGoodFailsAfterTheBound()
{
    RefusingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
    const int before = int(sink.asked.size());
    sink.refuseAll = true;
    QElapsedTimer t;
    t.start();
    sink.dead = true;
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 8000);
    const qint64 took = t.elapsed();
    QVERIFY2(took >= 1900 && took <= 4000, qPrintable(QStringLiteral("failed after %1 ms").arg(took)));
    QCOMPARE(failed.first().at(0).toString(), QStringLiteral("No audio device could be opened."));
    QCOMPARE(ended.count(), 0);
    const int tries = sink.askedSince(before);
    QVERIFY2(tries >= 10 && tries <= 25, qPrintable(QStringLiteral("%1 tries").arg(tries)));
    QVERIFY(allAskedTheFilesFormat(sink, before));
    // Once failed, nothing more is asked.
    QTest::qWait(1000);
    QCOMPARE(sink.askedSince(before), tries);
}

void AudioEngineLostRetryTest::everyRestartAsksTheSessionsOwnFormat()
{
    // The first session is the file's own format. Lost, a device that now takes only 48 kHz stereo is
    // never given the file's 44.1 kHz samples as if they were 48 kHz: the file fails after the bound.
    RefusingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    QCOMPARE(sink.asked.size(), 1);
    QVERIFY(allAskedTheFilesFormat(sink, 0));
    drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
    const int before = int(sink.asked.size());
    sink.onlyFallback = true;
    sink.dead = true;
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 8000);
    QCOMPARE(sink.sessions.size(), 1); // no second session, at 48 kHz or any rate
    QVERIFY(sink.askedSince(before) >= 2);
    QVERIFY2(allAskedTheFilesFormat(sink, before), "a restart asked for another format than the session's");
    QCOMPARE(ended.count(), 0);
}

void AudioEngineLostRetryTest::aPauseHoldsTheTries()
{
    // Paused, the engine asks nothing; at play the tries begin again, and the bound with them.
    RefusingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
    const int before = int(sink.asked.size());
    sink.refuseAll = true;
    sink.dead = true;
    QTRY_VERIFY_WITH_TIMEOUT(sink.askedSince(before) >= 1, 2000);
    engine.pause();
    const int paused = int(sink.asked.size());
    QTest::qWait(3000);
    QCOMPARE(int(sink.asked.size()), paused);
    QCOMPARE(failed.count(), 0);
    QElapsedTimer t;
    t.start();
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 8000);
    QVERIFY2(t.elapsed() >= 1900, qPrintable(QStringLiteral("failed %1 ms after play").arg(t.elapsed())));
    QVERIFY(int(sink.asked.size()) > paused);
}

QTEST_MAIN(AudioEngineLostRetryTest)
#include "tst_audioengine_lost_retry.moc"
