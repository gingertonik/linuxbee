// LOCKED ACCEPTANCE TEST (G1C-LOCKS: four faults of AE-LOST's tries that only the review's probe caught).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-LOST). The review of G-1c round 2
// (logs/review-fix-g1c2-review.md, needs-planner 4) found the locked rows did not catch: the pump going on
// past a refused try (handing over, ending the file, or counting a join with no session); a seek that
// leaves the tries running; a stop or a load that leaves them running. These rows lock what round 2 built.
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

class RefusingSink : public PcmSink {
public:
    qint64 capacity = 88200;
    qint64 queued = 0;
    bool running = false;
    bool dead = false;
    int refuseNext = 0;
    bool refuseAll = false;
    int asked = 0;
    QList<QByteArray> sessions;

    bool start(const PcmFormat &) override
    {
        ++asked;
        const bool take = !refuseAll && refuseNext <= 0;
        if (refuseNext > 0)
            --refuseNext;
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

}

class AudioEngineLostMoreTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void allOfTheFileHandedThenLostFailsAndDoesNotEnd();
    void aJoinIsCountedOnlyOnceASessionStarts();
    void aSeekDuringTheTriesEndsThem();
    void aStopOrALoadDuringTheTriesEndsThem();

private:
    QTemporaryDir m_dir;
    QString a, b;
    qint64 lenA = 123457 * 8;
};

void AudioEngineLostMoreTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(QStringLiteral("a.flac"));
    b = m_dir.filePath(QStringLiteral("b.flac"));
    QVERIFY(piece(a, 0, 123457));
    QVERIFY(piece(b, 123457, 211657));
}

void AudioEngineLostMoreTest::allOfTheFileHandedThenLostFailsAndDoesNotEnd()
{
    // (a) Every byte of the file is with the sink when the session is lost, and no session starts again:
    // the file fails at the bound. While the tries run nothing is handed over and the file does not end.
    RefusingSink sink;
    sink.capacity = lenA + 88200; // the whole file fits
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(sink.written(), lenA, 10000);
    sink.refuseAll = true;
    sink.dead = true;
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 8000);
    QCOMPARE(failed.first().at(0).toString(), QStringLiteral("No audio device could be opened."));
    QCOMPARE(ended.count(), 0);
    QCOMPARE(sink.sessions.size(), 1);
    QCOMPARE(sink.written(), lenA);
}

void AudioEngineLostMoreTest::aJoinIsCountedOnlyOnceASessionStarts()
{
    // (b) A join made and not yet heard, then the session lost and refused three times: `advanced` comes
    // when a session starts again, not while the tries run.
    RefusingSink sink;
    sink.capacity = 2 * lenA; // all of A and the head of B fit, and nothing is drained: the join is made
                              // and not heard
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.written() > lenA + 8800, 10000); // some of B is handed
    QCOMPARE(advanced.count(), 0);
    const int before = sink.asked;
    sink.refuseNext = 3;
    sink.dead = true;
    QTRY_VERIFY_WITH_TIMEOUT(sink.asked >= before + 2, 3000); // the tries are running
    QCOMPARE(advanced.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(sink.sessions.size(), 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(advanced.count(), 1, 2000);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
}

void AudioEngineLostMoreTest::aSeekDuringTheTriesEndsThem()
{
    // (c) A seek whose start is taken ends the tries: nothing more is asked of the sink by them.
    RefusingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
    const int before = sink.asked;
    sink.refuseNext = 1;
    sink.dead = true;
    QTRY_VERIFY_WITH_TIMEOUT(sink.asked >= before + 1, 2000); // the first try, refused
    engine.seek(1000);
    const int afterSeek = sink.asked;
    QCOMPARE(sink.sessions.size(), 2); // the seek's own start was taken
    QTest::qWait(500); // five tries' time
    QCOMPARE(sink.asked, afterSeek);
    QCOMPARE(failed.count(), 0);
}

void AudioEngineLostMoreTest::aStopOrALoadDuringTheTriesEndsThem()
{
    // (d) A stop ends the tries: no try and no failure after it. A file loaded and played later plays,
    // with one start. Then the same with a load in place of the stop.
    for (int byLoad = 0; byLoad < 2; ++byLoad) {
        RefusingSink sink;
        FfmpegAudioBackend engine(&sink);
        QSignalSpy failed(&engine, &AudioBackend::failed);
        QSignalSpy ended(&engine, &AudioBackend::ended);
        engine.load(a);
        engine.play();
        drainUntil(sink, [&] { return sink.written() >= 2 * 88200; });
        const int before = sink.asked;
        sink.refuseAll = true;
        sink.dead = true;
        QTRY_VERIFY_WITH_TIMEOUT(sink.asked >= before + 1, 2000);
        if (byLoad)
            engine.load(a);
        else
            engine.stop();
        const int stopped = sink.asked;
        QTest::qWait(2500); // past the bound
        QVERIFY2(sink.asked == stopped, byLoad ? "tries after a load" : "tries after a stop");
        QCOMPARE(failed.count(), 0);
        sink.refuseAll = false;
        if (!byLoad)
            engine.load(a);
        engine.play();
        QCOMPARE(sink.asked, stopped + 1); // one start, the play's own
        drainUntil(sink, [&] { return ended.count() > 0; });
        QCOMPARE(ended.count(), 1);
        QCOMPARE(failed.count(), 0);
    }
}

QTEST_MAIN(AudioEngineLostMoreTest)
#include "tst_audioengine_lost_more.moc"
