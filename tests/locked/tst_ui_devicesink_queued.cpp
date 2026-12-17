// LOCKED ACCEPTANCE TEST (G-1b, AD-QUEUED: the device sink says how much it holds unplayed). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-device.md (AD-QUEUED). As tst_ui_audiodevice: a machine that builds
// linuxBee may have no sound device, and a test never makes a noise. The rows with a session skip
// where there is no device, and write only silence.
#include <QtTest>

#include <algorithm>
#include <vector>

#include "audio/devicesink.h"

using linuxbee::PcmFormat;
using linuxbee::ui::DeviceSink;

class DeviceSinkQueuedTest : public QObject {
    Q_OBJECT
private slots:
    void nothingWithoutASession();
    void whatIsWrittenIsHeldThenPlayed();
    void aPauseHoldsIt();

private:
    static bool startAny(DeviceSink &sink)
    {
        return sink.start({ 44100, 2 }) || sink.start({ 48000, 2 });
    }
    static qint64 writeSilence(DeviceSink &sink, qint64 bytes)
    {
        const std::vector<float> silence(size_t(bytes / 4), 0.0f);
        return sink.write(reinterpret_cast<const char *>(silence.data()), bytes);
    }
};

void DeviceSinkQueuedTest::nothingWithoutASession()
{
    DeviceSink sink;
    QCOMPARE(sink.queuedBytes(), qint64(0));
    sink.stop();
    QCOMPARE(sink.queuedBytes(), qint64(0));
}

void DeviceSinkQueuedTest::whatIsWrittenIsHeldThenPlayed()
{
    DeviceSink sink;
    if (!startAny(sink))
        QSKIP("no usable sound device here");
    const qint64 bytesPerFrame = sink.format().bytesPerFrame();
    const qint64 wrote = writeSilence(sink, std::min<qint64>(sink.bytesFree(), 8192));
    QVERIFY(wrote > 0);
    const qint64 held = sink.queuedBytes();
    QVERIFY2(held > 0 && held <= wrote, qPrintable(QStringLiteral("held %1 of %2").arg(held).arg(wrote)));
    QCOMPARE(held % bytesPerFrame, qint64(0));
    QTRY_VERIFY_WITH_TIMEOUT(sink.idle(), 5000);
    QCOMPARE(sink.queuedBytes(), qint64(0));
    sink.stop();
    QCOMPARE(sink.queuedBytes(), qint64(0));
}

void DeviceSinkQueuedTest::aPauseHoldsIt()
{
    DeviceSink sink;
    if (!startAny(sink))
        QSKIP("no usable sound device here");
    sink.setPaused(true);
    // A paused sink takes nothing (AD-WRITE), so a session with something held is paused after the write.
    sink.setPaused(false);
    QVERIFY(writeSilence(sink, std::min<qint64>(sink.bytesFree(), 32768)) > 0);
    sink.setPaused(true);
    QTest::qWait(50);
    const qint64 held = sink.queuedBytes();
    QTest::qWait(300);
    QCOMPARE(sink.queuedBytes(), held); // nothing is played while paused
    sink.stop();
    QCOMPARE(sink.queuedBytes(), qint64(0)); // AD-STOP drops it
}

QTEST_MAIN(DeviceSinkQueuedTest)
#include "tst_ui_devicesink_queued.moc"
