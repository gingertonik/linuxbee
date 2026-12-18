// LOCKED ACCEPTANCE TEST (G1C-LOCKS: AD-LOST's stall rule, apart from the device). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/audio-device.md (AD-LOST). The rule lived in DeviceSink, which needs a sound
// device, so the only row for the pause fix of G-1c round 2 skipped in CI (the review's item 3). Here the
// rule is StallWatch's, driven with given times; DeviceSink keeps it and tells it of each start, pause and
// resume. That DeviceSink does tell it is the device rows' (tst_ui_devicesink_pause), which skip in CI.
#include <QtTest>

#include "audio/stallwatch.h"

using linuxbee::ui::StallWatch;

class StallWatchTest : public QObject {
    Q_OBJECT
private slots:
    void playingIsNoStall();
    void threeSecondsOfNothingWhileHoldingIsAStall();
    void anEmptySessionIsNoStall();
    void aPauseAndItsEndStartTheCountAgain();
};

void StallWatchTest::playingIsNoStall()
{
    StallWatch w;
    w.restart(0, 0);
    QVERIFY(!w.stalled(100, true, false, 1000));
    QVERIFY(!w.stalled(200, true, false, 3500)); // it played since the last look
    QVERIFY(!w.stalled(300, true, false, 6400));
}

void StallWatchTest::threeSecondsOfNothingWhileHoldingIsAStall()
{
    StallWatch w;
    w.restart(500, 0);
    QVERIFY(!w.stalled(500, true, false, 1000));
    QVERIFY(!w.stalled(500, true, false, 2999));
    QVERIFY(w.stalled(500, true, false, 3000));
    QCOMPARE(StallWatch::kStallMs, qint64(3000));
}

void StallWatchTest::anEmptySessionIsNoStall()
{
    StallWatch w;
    w.restart(0, 0);
    QVERIFY(!w.stalled(0, false, false, 5000)); // holds nothing: no stall, and the count starts again
    QVERIFY(!w.stalled(0, true, false, 7999));
    QVERIFY(w.stalled(0, true, false, 8000));
}

void StallWatchTest::aPauseAndItsEndStartTheCountAgain()
{
    // The device sink's own sequence: played, paused (nobody asks while paused), resumed, asked at once.
    StallWatch w;
    w.restart(0, 0);
    QVERIFY(!w.stalled(40, true, false, 1000));
    w.restart(40, 1000); // the pause
    QVERIFY(!w.stalled(40, true, true, 4500)); // paused: no stall, whatever the time
    w.restart(40, 9000); // the resume, 8 s later
    QVERIFY2(!w.stalled(40, true, false, 9001), "a long pause read as a stall at the first ask after it");
    QVERIFY(!w.stalled(40, true, false, 11999));
    QVERIFY(w.stalled(40, true, false, 12000)); // a real stall after the resume still counts
}

QTEST_MAIN(StallWatchTest)
#include "tst_ui_stallwatch.moc"
