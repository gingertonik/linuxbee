#pragma once
#include <QtGlobal>

// AD-LOST's stall rule, apart from the device, so that a test can drive it with given times.
// Contract: docs/spec/audio-device.md (AD-LOST). DeviceSink keeps one per session.
namespace linuxbee::ui {

class StallWatch {
public:
    static constexpr qint64 kStallMs = 3000;
    // A new session, a pause, or the end of one: the count starts again from `nowMs`.
    void restart(qint64 processedUs, qint64 nowMs);
    // True when nothing was played for kStallMs while the session held something and was not
    // paused. A paused session, an empty one, or one that played since the last look starts the
    // count again.
    bool stalled(qint64 processedUs, bool holdsSomething, bool paused, qint64 nowMs);

private:
    qint64 m_processedUs = 0;
    qint64 m_sinceMs = 0;
};

}
