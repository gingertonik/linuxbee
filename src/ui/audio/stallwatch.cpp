#include "audio/stallwatch.h"

// AD-LOST's stall rule, apart from the device: nothing played for kStallMs while the session held
// something and was not paused. Times are given, so a test can drive it.
namespace linuxbee::ui {

void StallWatch::restart(qint64 processedUs, qint64 nowMs)
{
    m_processedUs = processedUs;
    m_sinceMs = nowMs;
}

bool StallWatch::stalled(qint64 processedUs, bool holdsSomething, bool paused, qint64 nowMs)
{
    // A paused session, an empty one, or one that played since the last look: no stall, and the
    // count starts again.
    if (paused || !holdsSomething || processedUs != m_processedUs) {
        restart(processedUs, nowMs);
        return false;
    }
    return nowMs - m_sinceMs >= kStallMs;
}

}
