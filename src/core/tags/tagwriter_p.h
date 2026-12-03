#pragma once
// Private to the core: helpers of tagwriter.cpp that its public header does not carry.
#include <QString>

namespace linuxbee {

// UN-WHOLE-TAG round 3: whether the tag library reads an ID3v2 tag of an MP3 or a WAV there that
// holds no frame (an empty or junk ID3 chunk, a header of size 0). False for a file that is not
// of the ID3v2 family, has no such tag, holds a frame, or cannot be read: a doubt is not "none".
bool id3v2TagHoldsNoFrame(const QString &filePath);

}
