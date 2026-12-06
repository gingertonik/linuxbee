// LOCKED ACCEPTANCE TEST (G-1: one sink session across the join of two files). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-NEXT, AE-JOIN, AE-HEARD, AE-REVOKE, AE-BOUND, AE-VOLUME).
// Design: logs/design-13-gapless.md §4 and §8 (G-0 and the consult). ffmpeg makes the fixtures here: a
// 441 Hz sine cut at sample 123,457 (no codec's frame edge), so a join that drops or repeats a sample
// shows in the bytes. The sink records every byte, and holds what it is given until the test drains
// it, or plays it at once; no device, no clock in the expected values, nothing heard.
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

const PcmFormat kFormat { 44100, 2 };

// Records every byte, session by session. `instant`: plays what it is given at once. Otherwise holds
// at most `capacity` bytes until drain().
class RecordingSink : public PcmSink {
public:
    bool instant = true;
    qint64 capacity = 88200;
    qint64 queued = 0;
    qint64 allWritten = 0;
    int starts = 0;
    int stops = 0;
    bool running = false;
    QList<QByteArray> sessions;

    bool start(const PcmFormat &) override
    {
        ++starts;
        running = true;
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
    qint64 bytesFree() const override
    {
        if (!running)
            return 0;
        return instant ? (1 << 20) : capacity - queued;
    }
    qint64 write(const char *data, qint64 bytes) override
    {
        const qint64 take = std::min(bytes, bytesFree());
        if (take <= 0)
            return 0;
        sessions.last().append(data, take);
        allWritten += take;
        if (!instant)
            queued += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    void drain(qint64 bytes) { queued -= std::min(bytes, queued); }
    QByteArray all() const
    {
        QByteArray out;
        for (const QByteArray &s : sessions)
            out += s;
        return out;
    }
};

QByteArray decode(const QString &path, qint64 startMs = 0)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), decodeArguments(path, startMs, kFormat));
    p.waitForFinished(30000);
    return p.readAllStandardOutput();
}

QByteArray scaled(QByteArray bytes, double gain)
{
    for (qsizetype i = 0; i + 4 <= bytes.size(); i += 4) {
        float v = 0;
        std::memcpy(&v, bytes.constData() + i, 4);
        v *= static_cast<float>(gain);
        std::memcpy(bytes.data() + i, &v, 4);
    }
    return bytes;
}

bool ffmpeg(const QStringList &args)
{
    QStringList all { QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"), QStringLiteral("-y") };
    all << args;
    return QProcess::execute(QStringLiteral("ffmpeg"), all) == 0;
}

// A piece of a 441 Hz stereo sine, from sample `from` to `to`, as FLAC.
bool piece(const QString &path, int rate, qint64 from, qint64 to)
{
    return ffmpeg({ QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("sine=frequency=441:sample_rate=%1:duration=10").arg(rate), QStringLiteral("-ac"),
        QStringLiteral("2"), QStringLiteral("-af"),
        QStringLiteral("atrim=start_sample=%1:end_sample=%2").arg(from).arg(to), QStringLiteral("-c:a"),
        QStringLiteral("flac"), path });
}

// Drains the sink a little at a time until `until()` holds, never past `limit` bytes played.
template<typename F>
qint64 drainUntil(RecordingSink &sink, qint64 played, qint64 limit, F until)
{
    QElapsedTimer t;
    t.start();
    while (!until() && t.elapsed() < 20000) {
        const qint64 step = std::min<qint64>({ 4400, sink.queued, limit - played });
        if (step > 0) {
            sink.drain(step);
            played += step;
        }
        QTest::qWait(5);
    }
    return played;
}

}

class AudioEngineJoinTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aJoinIsOneSessionAndExact_data();
    void aJoinIsOneSessionAndExact();
    void advancedComesWhenTheJoinIsHeard();
    void noJoinAcrossAFormatChange();
    void aNextThatCannotPlayIsDropped();
    void clearNextBeforeTheJoin();
    void aJoinIsTakenBackUntilHeard_data();
    void aJoinIsTakenBackUntilHeard();
    void aSeekInTheWindowStartsTheNextAgain();
    void eachFileHasItsOwnGain();
    void aLateNextJoinsInTheSameSession();
    void aNextThatNeverAnswersEndsTheFirst();

private:
    QTemporaryDir m_dir;
    QString a, b, b2, c, text, late, fifo, slowFfmpeg;
    QByteArray decA, decB;
};

void AudioEngineJoinTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(QStringLiteral("a.flac"));
    b = m_dir.filePath(QStringLiteral("b.flac"));
    b2 = m_dir.filePath(QStringLiteral("b2.flac"));
    c = m_dir.filePath(QStringLiteral("c48k.flac"));
    late = m_dir.filePath(QStringLiteral("late-b.flac"));
    QVERIFY(piece(a, 44100, 0, 123457)); // 2.8 s
    QVERIFY(piece(b, 44100, 123457, 211657)); // 2.0 s
    QVERIFY(piece(b2, 44100, 211657, 255757)); // 1.0 s
    QVERIFY(piece(c, 48000, 0, 48000)); // another rate
    QVERIFY(QFile::copy(b, late));
    text = m_dir.filePath(QStringLiteral("notes.flac"));
    QFile t(text);
    QVERIFY(t.open(QIODevice::WriteOnly));
    t.write("not music\n");
    t.close();
    fifo = m_dir.filePath(QStringLiteral("never.flac"));
    QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    // An ffmpeg that starts the file named late-b 300 ms late, and any other at once.
    slowFfmpeg = m_dir.filePath(QStringLiteral("slow-ffmpeg"));
    QFile s(slowFfmpeg);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\ncase \"$*\" in *late-b.flac*) sleep 0.3 ;; esac\nexec ffmpeg \"$@\"\n");
    s.close();
    QVERIFY(s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    decA = decode(a);
    decB = decode(b);
    QCOMPARE(decA.size(), qsizetype(123457 * 8));
    QCOMPARE(decB.size(), qsizetype(88200 * 8));
}

void AudioEngineJoinTest::aJoinIsOneSessionAndExact_data()
{
    QTest::addColumn<bool>("itself");
    QTest::newRow("two files") << false;
    QTest::newRow("repeat one: a file joined to itself") << true;
}

void AudioEngineJoinTest::aJoinIsOneSessionAndExact()
{
    QFETCH(bool, itself);
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(itself ? a : b, 1.0, 7);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
    QCOMPARE(sink.starts, 1); // AE-JOIN: no stop, no start between the two
    QCOMPARE(sink.sessions.size(), 1);
    const QByteArray expected = decA + (itself ? decA : decB);
    QCOMPARE(sink.all().size(), expected.size());
    QVERIFY2(sink.all() == expected, "the bytes across the join are not the two decodes end to end");
}

void AudioEngineJoinTest::advancedComesWhenTheJoinIsHeard()
{
    RecordingSink sink;
    sink.instant = false; // 250 ms, as Qt's buffer on the owner's machine
    FfmpegAudioBackend engine(&sink);
    QStringList events;
    connect(&engine, &AudioBackend::advanced, this, [&](quint64 t) { events << QStringLiteral("advanced %1").arg(t); });
    connect(&engine, &AudioBackend::durationChanged, this, [&](qint64 ms) { events << QStringLiteral("duration %1").arg(ms); });
    connect(&engine, &AudioBackend::positionChanged, this, [&](qint64 ms) { events << QStringLiteral("position %1").arg(ms); });
    connect(&engine, &AudioBackend::ended, this, [&]() { events << QStringLiteral("ended"); });
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    const qint64 lenA = decA.size();
    // Play A until the first bytes of B have been handed over, but not past A's end.
    qint64 played = drainUntil(sink, 0, lenA, [&] { return sink.allWritten > lenA; });
    QVERIFY2(sink.allWritten > lenA, "B's first bytes never followed A's");
    QVERIFY(played < lenA);
    QTest::qWait(100);
    QVERIFY2(!events.join(QLatin1Char(',')).contains(QStringLiteral("advanced")), "advanced before the join was heard");
    for (const QString &e : std::as_const(events))
        if (e.startsWith(QStringLiteral("position ")))
            QVERIFY2(e.mid(9).toLongLong() <= 2800, qPrintable(e)); // A's positions, within A
    // Now play exactly to the join.
    sink.drain(lenA - played);
    QTRY_VERIFY_WITH_TIMEOUT(events.contains(QStringLiteral("advanced 7")), 5000);
    const qsizetype at = events.indexOf(QStringLiteral("advanced 7"));
    QVERIFY2(events.size() > at + 2, qPrintable(events.mid(at).join(QLatin1Char(','))));
    QVERIFY2(events.at(at + 1).startsWith(QStringLiteral("duration ")), qPrintable(events.mid(at).join(QLatin1Char(','))));
    QVERIFY(std::abs(events.at(at + 1).mid(9).toLongLong() - 2000) <= 1);
    QCOMPARE(events.at(at + 2), QStringLiteral("position 0")); // B's positions, from 0
    QCOMPARE(events.count(QStringLiteral("ended")), 0);
    QCOMPARE(sink.starts, 1);
}

void AudioEngineJoinTest::noJoinAcrossAFormatChange()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(c, 1.0, 7);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QTest::qWait(700);
    QCOMPARE(advanced.count(), 0); // the player loads the next file the ordinary way
    QCOMPARE(failed.count(), 0);
    QCOMPARE(ended.count(), 1);
    QVERIFY(sink.all() == decA);
}

void AudioEngineJoinTest::aNextThatCannotPlayIsDropped()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(text, 1.0, 7);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QTest::qWait(700);
    QCOMPARE(advanced.count(), 0);
    QCOMPARE(failed.count(), 0); // its failure is the player's ordinary load's to report (X-ERROR)
    QVERIFY(sink.all() == decA);
}

void AudioEngineJoinTest::clearNextBeforeTheJoin()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.clearNext();
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QTest::qWait(300);
    QCOMPARE(advanced.count(), 0);
    QVERIFY(sink.all() == decA);
}

void AudioEngineJoinTest::aJoinIsTakenBackUntilHeard_data()
{
    QTest::addColumn<bool>("byAnotherNext");
    QTest::newRow("clearNext") << false;
    QTest::newRow("setNext of another path") << true;
}

void AudioEngineJoinTest::aJoinIsTakenBackUntilHeard()
{
    QFETCH(bool, byAnotherNext);
    RecordingSink sink;
    sink.instant = false;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    const qint64 lenA = decA.size();
    qint64 played = drainUntil(sink, 0, lenA, [&] { return sink.allWritten > lenA; });
    QVERIFY2(sink.allWritten > lenA, "B's first bytes never followed A's");
    if (byAnotherNext)
        engine.setNext(b2, 1.0, 8);
    else
        engine.clearNext();
    const qint64 handedAtRevoke = sink.allWritten;
    const int stopsAtRevoke = sink.stops;
    QTest::qWait(100);
    QCOMPARE(sink.allWritten, handedAtRevoke); // no more of B is handed over
    QCOMPARE(ended.count(), 0); // A is still sounding
    sink.drain(lenA - played); // A is now all played; B's head is still held
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
    QVERIFY(sink.stops > stopsAtRevoke); // the sink was stopped at the join, dropping B's head
    QCOMPARE(advanced.count(), 0);
    QVERIFY(!position.isEmpty());
    QVERIFY(std::abs(position.last().at(0).toLongLong() - 2799) <= 1); // A's end: 123,457 samples
    QTest::qWait(300);
    QCOMPARE(sink.allWritten, handedAtRevoke);
}

void AudioEngineJoinTest::aSeekInTheWindowStartsTheNextAgain()
{
    RecordingSink sink;
    sink.instant = false;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(a);
    engine.setNext(b, 1.0, 7);
    engine.play();
    const qint64 lenA = decA.size();
    drainUntil(sink, 0, lenA, [&] { return sink.allWritten > lenA; });
    QVERIFY2(sink.allWritten > lenA, "B's first bytes never followed A's");
    const int startsBefore = sink.starts;
    sink.instant = true; // from here the sink plays at once
    engine.seek(500); // the window belongs to A
    QCOMPARE(advanced.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(sink.starts, startsBefore + 1); // AE-SEEK's restart, and then one session to the end
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
    const QByteArray expected = decode(a, 500) + decB; // B from its first sample
    QCOMPARE(sink.sessions.last().size(), expected.size());
    QVERIFY2(sink.sessions.last() == expected, "after the seek: not A from 500 ms, then B whole");
}

void AudioEngineJoinTest::eachFileHasItsOwnGain()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(a);
    engine.setGain(0.5);
    engine.setNext(b, 0.25, 9);
    engine.setNextGain(0.5); // a change of gain mode: the same next, the same token
    engine.setVolume(1.0);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(9));
    QCOMPARE(sink.starts, 1);
    const QByteArray expected = scaled(decA, 0.5) + scaled(decB, 0.5);
    QVERIFY2(sink.all() == expected, "each file's samples are not scaled by its own gain, exactly at the join");
}

void AudioEngineJoinTest::aLateNextJoinsInTheSameSession()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink, nullptr, slowFfmpeg);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(a);
    engine.setNext(late, 1.0, 7); // its decoder answers 300 ms after it is started, A long played out
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(sink.starts, 1); // AE-BOUND: the session waited for it
    QVERIFY2(sink.all() == decA + decB, "a late next is not joined exactly");
}

void AudioEngineJoinTest::aNextThatNeverAnswersEndsTheFirst()
{
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    // Declared after the engine, so it runs first at the end: gives the pipe a writer and closes it, so
    // whatever is still waiting on it (a read of the next file's tags, its ffmpeg) is let go.
    struct LetGo {
        QString path;
        ~LetGo()
        {
            const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_NONBLOCK);
            if (fd >= 0)
                ::close(fd);
        }
    } letGo { fifo };
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(a);
    engine.setNext(fifo, 1.0, 7); // a file nothing can be read from: its tags, its audio
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(sink.allWritten, qint64(decA.size()), 20000); // A is not held back by it
    QElapsedTimer sinceA;
    sinceA.start();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
    QVERIFY2(sinceA.elapsed() < 2000, qPrintable(QStringLiteral("ended %1 ms after A was played").arg(sinceA.elapsed())));
    QCOMPARE(advanced.count(), 0);
    QCOMPARE(failed.count(), 0);
}

QTEST_MAIN(AudioEngineJoinTest)
#include "tst_audioengine_join.moc"
