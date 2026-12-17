// LOCKED ACCEPTANCE TEST (G-1c, AD-LOST and AD-MOVED: what the device sink says when it has no reason
// to). Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-device.md (AD-LOST, AD-MOVED). A machine that builds linuxBee may
// have no sound device, and a test never makes a noise or takes a device away: the rows with a session
// skip where there is none. That a lost or changed device is noticed is for a person to check, on the
// owner's machine (the review), not here.
#include <QtTest>

#include "audio/devicesink.h"

using linuxbee::ui::DeviceSink;

class DeviceSinkLostTest : public QObject {
    Q_OBJECT
private slots:
    void nothingWithoutASession();
    void nothingForAFreshSession();
};

void DeviceSinkLostTest::nothingWithoutASession()
{
    DeviceSink sink;
    QVERIFY(!sink.failed());
    QVERIFY(!sink.moved());
}

void DeviceSinkLostTest::nothingForAFreshSession()
{
    DeviceSink sink;
    if (!sink.start({ 44100, 2 }) && !sink.start({ 48000, 2 }))
        QSKIP("no usable sound device here");
    QVERIFY(!sink.failed());
    QVERIFY(!sink.moved());
    QTest::qWait(200); // nothing written: an empty session is not a stalled one
    QVERIFY(!sink.failed());
    sink.stop();
    QVERIFY(!sink.failed());
    QVERIFY(!sink.moved());
}

QTEST_MAIN(DeviceSinkLostTest)
#include "tst_ui_devicesink_lost.moc"
