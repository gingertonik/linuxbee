#pragma once

namespace linuxbee::tags {

// R-RAW, W-RAW: makes the tag library open every MPEG-4 file with an item factory that keeps a
// freeform item that is marked as text and is not (bytes that are not UTF-8, or a zero byte) as
// bytes: it is not shown, and it is written back as it was. Safe to call again and from any
// thread; the first call does the work.
void keepRawFreeformItems();

} // namespace linuxbee::tags
