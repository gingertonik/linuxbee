// LOCKED ACCEPTANCE TEST (G-1b: positions follow what the sink has played, not what it was handed).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-POSITION, AE-QUEUED). Design: logs/design-13-gapless.md
// §8 (the consult). On this machine Qt's buffer is 250 ms (G-0), so a position of what was handed runs a
// quarter of a second ahead of what is heard. The sink here holds what it is given until the test
// drains it by hand: no clock, no device, nothing heard.
#include <QSignalSpy>
#include <QtTest>

#include <algorithm>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

QString tone()
{
    return QStringLiteral(LINUXBEE_TEST_DATA "/playback/tone.flac"); // 1 s, 440 Hz, 44100 Hz stereo
}

// Holds at most `capacity` bytes; plays them only when the test calls drain().
class HandSink : public PcmSink {
public:
    explicit HandSink(qint64 capacity)
        : capacity(capacity)
    {
    }
    qint64 capacity;
    qint64 queued = 0;
    qint64 written = 0; // since the last start
    qint64 allWritten = 0;
    bool running = false;
    bool paused = false;
    int stops = 0;

    bool start(const PcmFormat &) override
    {
        running = true;
        paused = false;
        queued = 0;
        written = 0;
        return true;
    }
    void stop() override
    {
        ++stops;
        running = false;
        queued = 0;
    }
    void setPaused(bool p) override { paused = p; }
    qint64 bytesFree() const override { return running && !paused ? capacity - queued : 0; }
    qint64 write(const char *, qint64 bytes) override
    {
        const qint64 take = std::min(bytes, bytesFree());
        queued += take;
        written += take;
        allWritten += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    void drain(qint64 bytes) { queued -= std::min(bytes, queued); }
};

// The engine's own arithmetic: whole frames of 44100 Hz stereo float, to whole ms.
qint64 ms(qint64 bytes)
{
    return (bytes / 8) * 1000 / 44100;
}

qint64 last(const QSignalSpy &spy)
{
    return spy.isEmpty() ? -1 : spy.last().at(0).toLongLong();
}

qint64 most(const QSignalSpy &spy)
{
    qint64 m = -1;
    for (const QList<QVariant> &a : spy)
        m = std::max(m, a.at(0).toLongLong());
    return m;
}

// Waits until the sink has taken all it will take for now (its writes stand still for 300 ms).
void settle(const HandSink &sink)
{
    qint64 before = -1;
    for (int i = 0; i < 100 && sink.allWritten != before; ++i) {
        before = sink.allWritten;
        QTest::qWait(300);
    }
}

}

class AudioEnginePlayedTest : public QObject {
    Q_OBJECT
private slots:
    void aFullBufferIsNotHeard();
    void positionsFollowWhatIsPlayed();
    void positionsMoveWhileNothingIsHanded();
    void aSeekStartsFromTheTarget();
    void aSinkThatHoldsNothingIsAsBefore();
};

void AudioEnginePlayedTest::aFullBufferIsNotHeard()
{
    HandSink sink(88200); // 250 ms, as Qt's default buffer here
    FfmpegAudioBackend engine(&sink);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    engine.load(tone());
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.written == 88200, 10000);
    settle(sink);
    QCOMPARE(sink.written, qint64(88200));
    QVERIFY2(most(position) <= 0, qPrintable(QStringLiteral("a position of %1 ms with nothing played")
                                                    .arg(most(position))));
}

void AudioEnginePlayedTest::positionsFollowWhatIsPlayed()
{
    HandSink sink(88200);
    FfmpegAudioBackend engine(&sink);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    engine.load(tone());
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.written == 88200, 10000);
    sink.drain(44100); // 125 ms played
    QTRY_COMPARE_WITH_TIMEOUT(last(position), ms(44100), 5000);
    settle(sink);
    QCOMPARE(most(position), ms(44100)); // and not what was handed meanwhile
    sink.drain(44100);
    QTRY_COMPARE_WITH_TIMEOUT(last(position), ms(88200), 5000);
}

void AudioEnginePlayedTest::positionsMoveWhileNothingIsHanded()
{
    HandSink sink(4 << 20); // takes the whole file at once
    FfmpegAudioBackend engine(&sink);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(tone());
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.written > 0, 10000);
    settle(sink); // everything is handed; ffmpeg is done
    const qint64 all = sink.written;
    QVERIFY(all >= 340000);
    QVERIFY2(most(position) <= 0, qPrintable(QStringLiteral("%1 ms before anything was played")
                                                    .arg(most(position))));
    for (int step = 1; step <= 3; ++step) {
        sink.drain(88200);
        QTRY_COMPARE_WITH_TIMEOUT(last(position), ms(88200 * step), 5000);
    }
    QCOMPARE(ended.count(), 0); // AE-END: not before the sink has played it all
    sink.drain(all);
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
    QCOMPARE(last(position), ms(all)); // the final position, just before ended()
}

void AudioEnginePlayedTest::aSeekStartsFromTheTarget()
{
    HandSink sink(88200);
    FfmpegAudioBackend engine(&sink);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    engine.load(tone());
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.written == 88200, 10000);
    const int stopsBefore = sink.stops;
    position.clear();
    engine.seek(600);
    QTRY_VERIFY_WITH_TIMEOUT(sink.stops > stopsBefore && sink.written == 88200, 10000);
    settle(sink);
    QVERIFY(!position.isEmpty());
    QCOMPARE(most(position), qint64(600)); // what was held before the seek is not played from it
    sink.drain(44100);
    QTRY_COMPARE_WITH_TIMEOUT(last(position), 600 + ms(44100), 5000);
}

void AudioEnginePlayedTest::aSinkThatHoldsNothingIsAsBefore()
{
    // AE-QUEUED: a sink that does not say what it holds holds nothing; positions are what was handed.
    class Plain : public PcmSink {
    public:
        qint64 written = 0;
        bool start(const PcmFormat &) override { return true; }
        void stop() override { }
        void setPaused(bool) override { }
        qint64 bytesFree() const override { return 1 << 20; }
        qint64 write(const char *, qint64 bytes) override
        {
            written += bytes;
            return bytes;
        }
        bool idle() const override { return true; }
    } sink;
    QCOMPARE(static_cast<const PcmSink &>(sink).queuedBytes(), qint64(0));
    FfmpegAudioBackend engine(&sink);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(tone());
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
    QCOMPARE(last(position), ms(sink.written));
}

QTEST_MAIN(AudioEnginePlayedTest)
#include "tst_audioengine_played.moc"
