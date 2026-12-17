// LOCKED ACCEPTANCE TEST (G-1c: a session that lasts a whole queue survives its device going away, and
// does not join onto a device the system no longer plays to). Written by the planner, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-LOST, AE-MOVED). Design: logs/design-13-gapless.md §8,
// the consult's risk 2: the stream is node.dont-reconnect, so after a join nothing reopens a lost or
// changed device, where before G-1 the next track's new session did. The sink here records every byte
// and is drained by the test; the test makes it fail, or say its device moved. No device, no clock.
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

const PcmFormat kFormat { 44100, 2 };

class FlakySink : public PcmSink {
public:
    qint64 capacity = 88200;
    qint64 queued = 0;
    qint64 allWritten = 0;
    int starts = 0;
    int stops = 0;
    bool running = false;
    bool dead = false; // the session has failed: it takes nothing and plays nothing
    bool deviceMoved = false;
    bool refuseStart = false;
    QList<QByteArray> sessions;

    bool start(const PcmFormat &) override
    {
        if (refuseStart)
            return false;
        ++starts;
        running = true;
        dead = false;
        queued = 0;
        sessions.append(QByteArray());
        return true;
    }
    void stop() override
    {
        ++stops;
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
        allWritten += take;
        queued += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    bool failed() const override { return running && dead; }
    bool moved() const override { return running && deviceMoved; }
    void drain(qint64 bytes)
    {
        if (!dead)
            queued -= std::min(bytes, queued);
    }
    QByteArray all() const
    {
        QByteArray out;
        for (const QByteArray &s : sessions)
            out += s;
        return out;
    }
};

QByteArray decode(const QString &path)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), decodeArguments(path, 0, kFormat));
    p.waitForFinished(30000);
    return p.readAllStandardOutput();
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

// Drains the sink a little at a time until `until()` holds (or 20 s pass).
template<typename F>
void drainUntil(FlakySink &sink, F until)
{
    QElapsedTimer t;
    t.start();
    while (!until() && t.elapsed() < 20000) {
        sink.drain(4400);
        QTest::qWait(5);
    }
}

}

class AudioEngineLostTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aLostSessionStartsAgainAndGoesOn();
    void aLostSessionThatCannotStartAgainFails();
    void aJoinLostBeforeItWasHeardCountsAsHeard();
    void aMovedDeviceMakesNoJoin();
    void aJoinMadeBeforeTheMoveGoesOn();

private:
    QTemporaryDir m_dir;
    QString a, b;
    QByteArray decA, decB;
};

void AudioEngineLostTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(QStringLiteral("a.flac"));
    b = m_dir.filePath(QStringLiteral("b.flac"));
    QVERIFY(piece(a, 0, 123457));
    QVERIFY(piece(b, 123457, 211657));
    decA = decode(a);
    decB = decode(b);
    QCOMPARE(decA.size(), qsizetype(123457 * 8));
    QCOMPARE(decB.size(), qsizetype(88200 * 8));
}

void AudioEngineLostTest::aLostSessionStartsAgainAndGoesOn()
{
    FlakySink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.allWritten >= 3 * 88200; });
    QVERIFY(sink.allWritten >= 3 * 88200);
    sink.dead = true; // the device went away: the session takes nothing and plays nothing
    QTRY_COMPARE_WITH_TIMEOUT(sink.starts, 2, 5000); // AE-LOST: a new session, at once
    QVERIFY(sink.stops >= 1);
    drainUntil(sink, [&] { return ended.count() > 0; });
    QCOMPARE(ended.count(), 1);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(sink.sessions.size(), 2);
    // Nothing decoded again and nothing skipped: the new session goes on from where the old one was
    // given its last bytes. (What the dead session held is lost, as it would be with a device.)
    QVERIFY2(sink.all() == decA, "the two sessions together are not the file's decode");
}

void AudioEngineLostTest::aLostSessionThatCannotStartAgainFails()
{
    FlakySink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.play();
    drainUntil(sink, [&] { return sink.allWritten >= 2 * 88200; });
    sink.refuseStart = true;
    sink.dead = true;
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000); // not silence
    QCOMPARE(failed.first().at(0).toString(), QStringLiteral("No audio device could be opened."));
    QCOMPARE(ended.count(), 0);
}

void AudioEngineLostTest::aJoinLostBeforeItWasHeardCountsAsHeard()
{
    FlakySink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    const qint64 lenA = decA.size();
    QElapsedTimer t;
    t.start();
    // Play until B's first bytes are with the sink, but not past A's end.
    qint64 played = 0;
    while (sink.allWritten <= lenA && t.elapsed() < 20000) {
        const qint64 step = std::min<qint64>({ 4400, sink.queued, lenA - played - 8 });
        if (step > 0) {
            sink.drain(step);
            played += step;
        }
        QTest::qWait(5);
    }
    QVERIFY2(sink.allWritten > lenA, "B's first bytes never followed A's");
    QCOMPARE(advanced.count(), 0);
    sink.dead = true; // A's last moments and B's head were in the lost buffer
    QTRY_COMPARE_WITH_TIMEOUT(advanced.count(), 1, 5000);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
    QCOMPARE(sink.starts, 2);
    drainUntil(sink, [&] { return ended.count() > 0; });
    QCOMPARE(ended.count(), 1);
    QCOMPARE(failed.count(), 0);
    QVERIFY2(sink.all() == decA + decB, "B does not go on from where it was given to the lost session");
}

void AudioEngineLostTest::aMovedDeviceMakesNoJoin()
{
    FlakySink sink;
    sink.deviceMoved = true; // the system now plays to another device than this session's
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    drainUntil(sink, [&] { return ended.count() > 0; });
    QTest::qWait(300);
    QCOMPARE(ended.count(), 1); // the player loads b the ordinary way: a new session, on the new device
    QCOMPARE(advanced.count(), 0);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(sink.starts, 1);
    QVERIFY(sink.all() == decA);
}

void AudioEngineLostTest::aJoinMadeBeforeTheMoveGoesOn()
{
    FlakySink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    drainUntil(sink, [&] { return sink.allWritten > decA.size(); });
    QVERIFY2(sink.allWritten > decA.size(), "B's first bytes never followed A's");
    sink.deviceMoved = true; // after the join was made: it is heard as made
    drainUntil(sink, [&] { return ended.count() > 0; });
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(ended.count(), 1);
    QCOMPARE(sink.starts, 1);
    QVERIFY(sink.all() == decA + decB);
}

QTEST_MAIN(AudioEngineLostTest)
#include "tst_audioengine_lost.moc"
