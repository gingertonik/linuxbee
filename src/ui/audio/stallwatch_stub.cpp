#include "audio/stallwatch.h"

// G1C-LOCKS stub: the builder replaces this file (AD-LOST).
namespace linuxbee::ui {

void StallWatch::restart(qint64 processedUs, qint64 nowMs)
{
    m_processedUs = processedUs;
    m_sinceMs = nowMs;
}

bool StallWatch::stalled(qint64, bool, bool, qint64)
{
    return false;
}

}
