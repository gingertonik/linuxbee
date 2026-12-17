// LOCKED ACCEPTANCE TEST (G-2, AE-BOUND: the wait for a late next file runs once, from the moment the
// loaded file was played out; a setNext that replaces the next file during it does not start it again).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-engine.md (AE-BOUND). The review of G-1: with two replacements during
// the wait, 1,110 ms of silence before ended() (the rule is at most 500 ms); G-2's X-JOIN names the next
// again on a queue edit, so it can reach this. The row is timed, so it calibrates: it first measures how
// long this machine's engine takes to end with the wait running once (T0), then replaces the next file
// at 0.4 T0 and 0.8 T0 and asks for an end within 1.35 T0. Restarting the wait would end near 1.8 T0.
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>

#include "playback/audioengine.h"

using namespace linuxbee;

namespace {

// Plays what it is given at once.
class InstantSink : public PcmSink {
public:
    bool start(const PcmFormat &) override { return true; }
    void stop() override { }
    void setPaused(bool) override { }
    qint64 bytesFree() const override { return 1 << 20; }
    qint64 write(const char *, qint64 bytes) override { return bytes; }
    bool idle() const override { return true; }
};

}

class AudioEngineBoundTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aReplacedNextDoesNotStartTheWaitAgain();

private:
    qint64 playToEnd(const QList<qreal> &replaceAt, qint64 t0);
    QTemporaryDir m_dir;
    QString a, slowFfmpeg;
    QStringList never;
};

void AudioEngineBoundTest::initTestCase()
{
    QVERIFY(m_dir.isValid());
    a = QStringLiteral(LINUXBEE_TEST_DATA "/playback/tone.flac"); // 1 s, 44100 Hz stereo
    for (int i = 0; i < 3; ++i) {
        const QString path = m_dir.filePath(QStringLiteral("never-%1.flac").arg(i)); // music, as tags go
        QVERIFY(QFile::copy(a, path));
        never << path;
    }
    // An ffmpeg that never answers for a file named never-*, and is itself the process ended on a stop.
    slowFfmpeg = m_dir.filePath(QStringLiteral("slow-ffmpeg"));
    QFile s(slowFfmpeg);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\ncase \"$*\" in *never-*) exec sleep 60 ;; esac\nexec ffmpeg \"$@\"\n");
    s.close();
    QVERIFY(s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

// From play() to ended(), in ms; the next file is replaced at the given fractions of t0.
qint64 AudioEngineBoundTest::playToEnd(const QList<qreal> &replaceAt, qint64 t0)
{
    InstantSink sink;
    FfmpegAudioBackend engine(&sink, nullptr, slowFfmpeg);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    engine.load(a);
    engine.setNext(never.at(0), 1.0, 1);
    QElapsedTimer t;
    t.start();
    engine.play();
    int next = 0;
    while (ended.isEmpty() && t.elapsed() < 10000) {
        if (next < replaceAt.size() && t.elapsed() >= qint64(replaceAt.at(next) * t0)) {
            engine.setNext(never.at(1 + next % 2), 1.0, quint64(2 + next)); // another file, another token
            ++next;
        }
        QTest::qWait(2);
    }
    const qint64 took = t.elapsed();
    if (ended.isEmpty() || !advanced.isEmpty())
        return -1;
    return took;
}

void AudioEngineBoundTest::aReplacedNextDoesNotStartTheWaitAgain()
{
    qint64 t0 = -1;
    for (int i = 0; i < 3; ++i) // the slowest of three: what this machine takes, the wait running once
        t0 = std::max(t0, playToEnd({}, 0));
    QVERIFY2(t0 > 0, "the loaded file never ended with a next that does not answer");
    QVERIFY2(t0 >= 450, qPrintable(QStringLiteral("ended %1 ms after play: no wait for the next at all").arg(t0)));
    const qint64 t1 = playToEnd({ 0.4, 0.8 }, t0);
    QVERIFY2(t1 > 0, "the loaded file never ended");
    QVERIFY2(t1 <= qint64(1.35 * t0),
        qPrintable(QStringLiteral("with two replacements: %1 ms, against %2 ms with none").arg(t1).arg(t0)));
}

QTEST_MAIN(AudioEngineBoundTest)
#include "tst_audioengine_bound.moc"
