// LOCKED ACCEPTANCE TEST (G-1L: three locks the review of G-1 found missing). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed
// to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-NEXT, AE-BOUND, AE-VOLUME, AE-READER). The review of G-1
// (logs/review-fix-g1-review.md, "Needs-planner" 1 to 3): G-1's locked rows did not catch
//   M6, the next file's tags read on the engine's own thread: its named pipe never reached the tag reader,
//      which refuses what is not a regular file. Here the engine's tag reader (AE-READER) is a stand-in
//      that stalls for one file, as a dead mount would.
//   M8, the 500 ms wait measured from the next file's start rather than from the loaded file played out:
//      its late row used a sink that plays at once. Here the sink is held, and the test lets the next
//      file's ffmpeg answer 150 ms after the loaded file is played out.
//   M9, the next file's head scaled by the loaded file's gain: its gain row ended with both at 0.5.
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <cstring>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

const PcmFormat kFormat { 44100, 2 };

class HeldSink : public PcmSink {
public:
    bool instant = false;
    qint64 capacity = 88200;
    qint64 queued = 0;
    qint64 allWritten = 0;
    int starts = 0;
    bool running = false;
    QByteArray bytes;
    bool start(const PcmFormat &) override
    {
        ++starts;
        running = true;
        queued = 0;
        return true;
    }
    void stop() override
    {
        running = false;
        queued = 0;
    }
    void setPaused(bool) override { }
    qint64 bytesFree() const override { return !running ? 0 : (instant ? (1 << 20) : capacity - queued); }
    qint64 write(const char *data, qint64 n) override
    {
        const qint64 take = std::min(n, bytesFree());
        if (take <= 0)
            return 0;
        bytes.append(data, take);
        allWritten += take;
        if (!instant)
            queued += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    void drain(qint64 n) { queued -= std::min(n, queued); }
};

QByteArray decode(const QString &path)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), decodeArguments(path, 0, kFormat));
    p.waitForFinished(30000);
    return p.readAllStandardOutput();
}

QByteArray scaled(QByteArray b, double gain)
{
    for (qsizetype i = 0; i + 4 <= b.size(); i += 4) {
        float v = 0;
        std::memcpy(&v, b.constData() + i, 4);
        v *= static_cast<float>(gain);
        std::memcpy(b.data() + i, &v, 4);
    }
    return b;
}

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

std::atomic<int> g_stalledReads { 0 };

// The tags of a file named *stall*: three seconds, as a dead mount would take; any other at once.
ReadResult stallingReader(const QString &path)
{
    if (path.contains(QLatin1String("stall"))) {
        ++g_stalledReads;
        QThread::msleep(3000);
    }
    return readTags(path, ReadOptions { false, false });
}

}

class AudioEngineJoinLocksTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void theNextFilesTagsAreReadOffTheEnginesThread();
    void theWaitRunsFromTheLoadedFilePlayedOut();
    void theNextFilesHeadHasItsOwnGain();

private:
    QTemporaryDir m_dir;
    QString a, b, stall, held, flag, heldFfmpeg;
    QByteArray decA, decB;
};

void AudioEngineJoinLocksTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(QStringLiteral("a.flac"));
    b = m_dir.filePath(QStringLiteral("b.flac"));
    QVERIFY(piece(a, 0, 123457));
    QVERIFY(piece(b, 123457, 211657));
    stall = m_dir.filePath(QStringLiteral("stall-b.flac"));
    held = m_dir.filePath(QStringLiteral("held-b.flac"));
    QVERIFY(QFile::copy(b, stall));
    QVERIFY(QFile::copy(b, held));
    decA = decode(a);
    decB = decode(b);
    QCOMPARE(decA.size(), qsizetype(123457 * 8));
    // An ffmpeg that, for held-b, waits until the test makes the flag file, then decodes.
    flag = m_dir.filePath(QStringLiteral("go"));
    heldFfmpeg = m_dir.filePath(QStringLiteral("held-ffmpeg"));
    QFile s(heldFfmpeg);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write(QStringLiteral("#!/bin/sh\ncase \"$*\" in *held-b.flac*) while [ ! -e '%1' ]; do sleep 0.01; done ;; esac\n"
                           "exec ffmpeg \"$@\"\n")
                .arg(flag)
                .toUtf8());
    s.close();
    QVERIFY(s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

void AudioEngineJoinLocksTest::theNextFilesTagsAreReadOffTheEnginesThread()
{
    // M6. setNext returns at once though the next file's tags take three seconds to read.
    // AMENDED by G1L-FLAKE (12-17): the sink is held, as in the other two rows. With an instant sink the
    // loaded file could be handed over whole and end before setNext was called, and setNext with nothing
    // loaded does nothing (AE-NEXT): the row failed 7 of 12 in CI's image. What it locks is unchanged.
    HeldSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setTagReader(stallingReader);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    engine.load(a);
    engine.play();
    QTRY_VERIFY(sink.allWritten > 0);
    QCOMPARE(ended.count(), 0); // the loaded file is still loaded: setNext has a file to follow
    const int before = g_stalledReads.load();
    QElapsedTimer t;
    t.start();
    engine.setNext(stall, 1.0, 7);
    const qint64 took = t.elapsed();
    QVERIFY2(took < 500, qPrintable(QStringLiteral("setNext took %1 ms").arg(took)));
    QTRY_COMPARE_WITH_TIMEOUT(g_stalledReads.load(), before + 1, 5000); // it is being read, by the engine's reader
    // The loaded file is played out while the next file's tags are still being read: it is not joined.
    QElapsedTimer out;
    out.start();
    while (ended.count() == 0 && out.elapsed() < 10000) {
        sink.drain(1 << 20);
        QTest::qWait(5);
    }
    QCOMPARE(ended.count(), 1);
    QCOMPARE(advanced.count(), 0);
    QVERIFY(sink.bytes == decA);
}

void AudioEngineJoinLocksTest::theWaitRunsFromTheLoadedFilePlayedOut()
{
    // M8. The next file's ffmpeg starts when the loaded file's has exited, long before the loaded file
    // is played out; it answers 150 ms after that. Measured from the loaded file played out, that is
    // within the 500 ms wait, so they join.
    QFile::remove(flag);
    HeldSink sink;
    FfmpegAudioBackend engine(&sink, nullptr, heldFfmpeg);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    engine.load(a);
    engine.setNext(held, 1.0, 7);
    engine.play();
    QElapsedTimer t;
    t.start();
    const qint64 lenA = decA.size();
    qint64 played = 0;
    while (played < lenA && t.elapsed() < 20000) { // play A out at twice real time, by the clock
        const qint64 allowed = (t.elapsed() * 705) / 8 * 8; // 44100 Hz stereo float is 352.8 bytes a ms
        const qint64 step = std::min<qint64>({ allowed - played, sink.queued, lenA - played });
        if (step > 0) {
            sink.drain(step);
            played += step;
        }
        QTest::qWait(2);
    }
    QCOMPARE(played, lenA);
    QVERIFY2(t.elapsed() >= 1000, "A was played out too fast for the row to mean anything");
    QTest::qWait(150);
    QFile f(flag);
    QVERIFY(f.open(QIODevice::WriteOnly)); // the next file's ffmpeg may go now
    f.close();
    while (ended.isEmpty() && t.elapsed() < 30000) {
        sink.drain(sink.queued);
        QTest::qWait(5);
    }
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(ended.count(), 1);
    QCOMPARE(sink.starts, 1);
    QVERIFY2(sink.bytes == decA + decB, "the late next is not joined exactly");
}

void AudioEngineJoinLocksTest::theNextFilesHeadHasItsOwnGain()
{
    // M9. The two files end with different gains: the next file's samples, its head included, are
    // scaled by its own.
    HeldSink sink;
    sink.instant = true;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    engine.load(a);
    engine.setGain(0.5);
    engine.setNext(b, 0.25, 9);
    engine.setNextGain(0.125);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(advanced.count(), 1);
    QVERIFY2(sink.bytes == scaled(decA, 0.5) + scaled(decB, 0.125), "a sample of the next file at the wrong gain");
}

QTEST_MAIN(AudioEngineJoinLocksTest)
#include "tst_audioengine_join_locks.moc"
