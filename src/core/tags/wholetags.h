#pragma once
#include <QByteArray>
#include <QString>

#include <optional>

// UN-WHOLE-TAG: an MP3's APEv2 tag and a WAV's RIFF INFO chunk, kept and given back by their
// bytes, outside the tag library. Qt types only.
// Contract: docs/spec/tag-undo.md (UN-WHOLE-TAG).
//
// Every function that writes works on the file it is given and nothing else: the writer gives it
// the temporary copy it is about to swap in, never the original. A length or an offset that does
// not fit the file's real size is a doubt, and a doubt is a refusal with words: the file is then
// left as it was (the caller drops the copy).
namespace linuxbee::tags {

// What was found in a file: `ok` is false (with `problem` in words) when it could not be read or
// a length did not fit the file; `bytes` is empty for a file that has none. For an INFO chunk,
// `before` is the ID of the chunk that followed it, empty when it was the last.
struct KeptWhole {
    bool ok = false;
    QByteArray bytes;
    QByteArray before;
    QString problem;
};

// The APEv2 tag of an MP3 (found from its footer at the end, before an ID3v1 tag), whole.
KeptWhole keepApeTag(const QString &path);

// The first RIFF INFO chunk of a WAV, whole, with its pad byte.
KeptWhole keepInfoChunk(const QString &path);

// Whether the file holds exactly this already (nothing to write for it). False on any doubt.
bool apeTagIs(const QString &path, const QByteArray &kept);
bool infoChunkIs(const QString &path, const QByteArray &kept, const QByteArray &before);

// Makes the file's APEv2 tag, or its INFO chunk, exactly the kept bytes: none where `kept` is
// empty. An INFO chunk goes before the chunk that followed it (compared in upper case, since the
// tag library writes `id3 ` as `ID3 `) and the RIFF size is set. The empty string when done; else
// the words for the refusal, and the file may be half-written, so it is for a copy only.
QString putApeTag(const QString &copy, const QByteArray &kept);
QString putInfoChunk(const QString &copy, const QByteArray &kept, const QByteArray &before);

// W-WHOLE-OUT round 3: the pictures stay. An APEv2 tag, given whole (with its header and footer, or
// empty for none), made again with only its picture items: each binary item whose key begins
// `Cover Art`, in any case, byte for byte and in order, with a header (version 2000, flags
// 0xA0000000) and a footer (0x80000000). Empty bytes when it has no such item; nullopt when its
// items cannot be read.
std::optional<QByteArray> apePicturesOnly(const QByteArray &tag);

// Whether another APEv2 tag stands right in front of the file's last one (true on any doubt).
bool apeTagStandsBehindTheLast(const QString &path);

// R-HIDDEN round 3: the items of the file's APEv2 tag, or of its INFO chunks, that the reader takes
// neither as text nor as a picture (tag-reading.md). 0 for a file with none; a part of the tag that
// cannot be read at all counts as one item.
int apeItemsUnread(const QString &path);
// R-HIDDEN, LOCK-WHOLE round 2: the same for a whole APEv2 tag's bytes; `keyLooks` (when given) is
// set to the number of times a key was compared with another or looked up in a set of keys.
int apeItemsUnreadOf(const QByteArray &tag, qint64 *keyLooks = nullptr);
int infoItemsUnread(const QString &path);

// w02, a file that had no ID3v2 tag has none after Undo: whether the file may hold an ID3v2 tag
// (an MP3's at its start, a WAV's ID3 chunk); true on any doubt. And the copy's ID3v2 tag taken
// out (every ID3 chunk of a WAV, with the RIFF size set). The empty string when done; else the
// words for the refusal, for a copy only.
bool id3v2MayBeIn(const QString &path);
QString takeOutId3v2(const QString &copy);

// Whether an ID3v2 tag stands behind the first (an MP3: an `ID3` header right after the tag at
// the start; a WAV: an ID3 chunk after the first one whose data begins with an `ID3` header).
// True on any doubt, and for a file that cannot be read. A file judged to have had no ID3v2 tag
// (its first tag holds no frame) with such a tag behind it is refused at the first write, since
// Undo would take both out.
bool id3v2StandsBehindTheFirst(const QString &path);

// UN-WHOLE-TAG round 5: what of `before` outside its tags is not in `after` as it was, in words;
// the empty string when nothing is lost. A WAV: every chunk but the INFO chunk and the chunks
// the tag library itself reads an ID3v2 tag from (asked of it, not judged by name), in order and
// byte for byte, and the INFO chunk exactly `kept` (when
// `kept` is not empty); both files must walk to their end. An MP3: the bytes between the ID3v2 tag
// at the start and the APEv2 and ID3v1 tags at the end, and the APEv2 tag exactly `kept` (when
// not empty). Any file that cannot be read or walked is a loss.
QString lostOutsideTheTags(const QString &before, const QString &after, const QByteArray &kept);

}
