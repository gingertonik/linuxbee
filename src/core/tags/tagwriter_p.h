#pragma once
// Private to the core: helpers of tagwriter.cpp that its public header does not carry.
#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

#include "tags/tagwriter.h"

namespace linuxbee {

// UN-WHOLE-TAG round 3: whether the tag library reads an ID3v2 tag of an MP3 or a WAV there that
// holds no frame (an empty or junk ID3 chunk, a header of size 0). False for a file that is not
// of the ID3v2 family, has no such tag, holds a frame, or cannot be read: a doubt is not "none".
bool id3v2TagHoldsNoFrame(const QString &filePath);

// UN-WHOLE-TAG round 5: the trial of a put-back, for WriteOptions::beforeReplace. `copy` is the
// save's complete copy, forced to the disk, about to replace `original`. The copy is copied to a
// spare beside it (the WS-NAME pattern), `putBack` is saved over the spare (it carries no
// pictures), and the spare must then: be saved Ok or Unchanged; read as `fieldsBefore` (the fields
// the file showed before the first write of the step); and lose nothing outside the tags, with
// `kept` the APEv2 tag or INFO chunk kept (tags::lostOutsideTheTags, `original` as it stands).
// The empty string when the trial holds, else the words for the refusal. The spare is removed on
// every path, an exception included; nothing is thrown.
QString tryThePutBack(const QString &copy, const QString &original, const TagChanges &putBack,
    const QMap<QString, QStringList> &fieldsBefore, const QByteArray &kept);

}
