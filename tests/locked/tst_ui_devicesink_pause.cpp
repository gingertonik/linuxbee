// LOCKED ACCEPTANCE TEST (G-1c round 2: AD-LOST's stall count across a pause). Written by the reviewer
// of G-1c and taken by the planner as it was proved (logs/review-g1c-r1/proposed/). The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/audio-device.md (AD-LOST): a stall is nothing played for 3 s while it held
// something and was NOT paused. The engine asks failed() only while it plays (its pump returns early while
// paused), so the first ask after a pause can come at once after the resume, before the device has
// processed anything again. A pause of more than 3 s must not read as a stall then. The rows with a
// session skip where there is no sound device (CI). Nothing audible: the bytes written are zero.
#include <QElapsedTimer>
#include <QtTest>

#include "audio/devicesink.h"

using linuxbee::ui::DeviceSink;

class DeviceSinkPauseTest : public QObject {
    Q_OBJECT
private slots:
    void aLongPauseIsNoStall();
};

void DeviceSinkPauseTest::aLongPauseIsNoStall()
{
    DeviceSink sink;
    if (!sink.start({ 48000, 2 }))
        QSKIP("no usable sound device here");
    const QByteArray silence(4800 * 8, '\0'); // 100 ms of digital zero
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 600) { // played, asked every 10 ms as the engine's pump asks
        QVERIFY(!sink.failed());
        if (sink.bytesFree() >= silence.size())
            sink.write(silence.constData(), silence.size());
        QTest::qWait(10);
    }
    QVERIFY(!sink.failed()); // the last ask before the pause
    QVERIFY(sink.queuedBytes() > 0);
    sink.setPaused(true);
    QTest::qWait(3500); // nobody asks while paused, as with the engine
    sink.setPaused(false);
    QVERIFY2(!sink.failed(), "a 3.5 s pause read as a stall at the first ask after the resume");
    t.restart();
    while (t.elapsed() < 500) {
        QVERIFY(!sink.failed());
        if (sink.bytesFree() >= silence.size())
            sink.write(silence.constData(), silence.size());
        QTest::qWait(10);
    }
    sink.stop();
}

QTEST_MAIN(DeviceSinkPauseTest)
#include "tst_ui_devicesink_pause.moc"
