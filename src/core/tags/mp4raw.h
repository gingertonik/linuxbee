#pragma once

namespace TagLib::MP4 {
class Item;
}

namespace linuxbee::tags {

// R-RAW, W-RAW: makes the tag library open every MPEG-4 file with an item factory that keeps a
// freeform item that is marked as text and is not (bytes that are not UTF-8, or a zero byte) as
// bytes: it is not shown, and it is written back as it was. Safe to call again and from any
// thread; the first call does the work.
void keepRawFreeformItems();

// W-RAW: whether an item read with that factory is such an item, kept whole. No change takes it
// out or matches it to a key: it is not shown.
bool isRawFreeformItem(const TagLib::MP4::Item &item);

} // namespace linuxbee::tags
