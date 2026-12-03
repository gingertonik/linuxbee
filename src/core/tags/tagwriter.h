#pragma once
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

#include "tags/tagreader.h"

// Changes the tags and pictures of one music file, in place.
// Contract: docs/spec/tag-writing.md; how a save reaches the disk: docs/spec/tag-safe-save.md. No
// TagLib type appears in this header.
namespace linuxbee {

// W-RATING, "the frames whole": one POPM frame of an ID3v2 tag, as it stands in the file.
struct RatingFrame {
    QString address; // whose rating it is
    int rating = 0; // the byte itself, 0 to 255
    quint32 counter = 0; // the play counter

    bool operator==(const RatingFrame &other) const
    {
        return address == other.address && rating == other.rating && counter == other.counter;
    }
};

// UN-RAW, W-PUTBACK-ENTRIES: one entry of a file as it is stored. `name` is the entry's name as
// the format has it: an ID3v2 frame's ID, with `TXXX:` and its description, or `COMM:` or `USLT:`
// and its language, a colon and its description; an MPEG-4 item's name (an atom, or
// `----:mean:name`); a Vorbis field's name; an APEv2 item's key in its own letters. `values` are
// its text values in order (a Vorbis entry has one value).
struct StorageEntry {
    QString name;
    QStringList values;

    bool operator==(const StorageEntry &other) const
    {
        return name == other.name && values == other.values;
    }
};

struct TagChanges {
    // Catalogue field name -> its new values. An empty list removes the
    // field. A field that is not named here is left exactly as it is.
    QMap<QString, QStringList> fields;
    // The same for tags outside the catalogue, by key (TrackTags::other).
    QMap<QString, QStringList> other;
    // When set, the file's embedded pictures become exactly this list.
    std::optional<QList<Picture>> pictures;
    // W-RATING, "the frames whole": when set, the POPM frames of the file's ID3v2 tag become
    // exactly this list, in order, whatever the Rating entry says. Meaningless for a file with
    // no ID3v2 tag family.
    std::optional<QList<RatingFrame>> ratingFrames;
    // UN-PUTBACK (tag-undo.md): set only by TagUndo::undo. Such a change may give a key a field is
    // read from, or a key outside printable ASCII, its values back (W-INVALID).
    bool putBack = false;
    // W-PUTBACK-ENTRIES, only with putBack: for a key (upper-case, as the reader names it) the
    // entries of the file that read into it, by name. For such a key the writer takes out every
    // entry that reads into it (but an MPEG-4 raw item) and writes these in place of the key's
    // values; an empty list takes them all out. A key with no row here is written by its values.
    QMap<QString, QList<StorageEntry>> entries;
    // UN-WHOLE-TAG, only with putBack: an MP3's APEv2 tag, or a WAV's first RIFF INFO chunk, as
    // its bytes were before the first write of the step; empty bytes mean there was none. The
    // writer makes the copy's tag or chunk exactly these, before the copy replaces the file. For
    // an INFO chunk, `infoBefore` is the ID of the chunk that followed it (empty: it was last).
    std::optional<QByteArray> apeTag;
    std::optional<QByteArray> infoChunk;
    QByteArray infoBefore;
    // UN-WHOLE-TAG round 2 (w02), only with putBack: the file had no ID3v2 tag (no ID3 chunk)
    // before the step's first write, but had an APEv2 tag (an INFO chunk). The writer takes the
    // ID3v2 tag the change made out of the copy after the kept tag is put back, and the put-back is
    // not unchanged while one is there. Meaningless for another kind of file.
    bool noId3v2 = false;

    bool isEmpty() const
    {
        return fields.isEmpty() && other.isEmpty() && !pictures.has_value()
            && !ratingFrames.has_value() && entries.isEmpty() && !apeTag.has_value()
            && !infoChunk.has_value();
    }
};

struct WriteOptions {
    enum class Id3Version { Keep, V23, V24 };
    // W-ID3VER: used when an ID3v2 tag is written (MP3, WAV). Keep: the version
    // the file's tag has; ID3v2.4 when it has none or an older one.
    Id3Version id3Version = Id3Version::Keep;
    // W-ID3V1: MP3 only. true keeps an ID3v1 tag in step; false removes it.
    bool writeId3v1 = true;
    // W-MTIME: true puts the file's modification time back after saving.
    bool keepModificationTime = false;
    // WS-HOOK: called once, when the new version of the file is complete
    // and about to replace the original; `newVersion` is its path. Returning
    // false abandons the save: the original stays as it is and the result is
    // Failed. Not called when nothing is written.
    std::function<bool(const QString &newVersion)> beforeReplace;
    // WS-HOOK: called once in every call, after the first look at the file and before it is
    // read. For the test, which is another program there.
    std::function<void()> afterFirstLook;
};

struct WriteResult {
    enum class Status {
        Ok, // saved
        Unchanged, // the file already says this; nothing was written
        NotFound,
        NotAudio,
        NotWritable,
        InvalidChange, // nothing was written; see problems
        Failed, // the tag library could not save
        HardLinked, // WS-LINK: the file has another name; nothing was written; see problems
        ChangedOnDisk, // WS-SAME: changed, or being saved, by another; nothing was written; see
                       // problems
    };
    Status status = Status::NotFound;
    // InvalidChange: one line per refused entry, each starting with the
    // field name or key it is about.
    QStringList problems;
    // W-ID3VER, "not kept": Ok only. One line for each value that is not in the
    // ID3v2.3 tag just written as this save meant it to be. Empty otherwise.
    QStringList notKept;

    bool ok() const { return status == Status::Ok || status == Status::Unchanged; }
};

WriteResult writeTags(
    const QString &filePath, const TagChanges &changes, const WriteOptions &options = { });

// W-RATING, "the frames whole": the POPM frames of the file's ID3v2 tag (MP3, WAV), in order.
// Nothing for a file that is not of the ID3v2 family or cannot be read; an empty list for one
// with no such frame.
std::optional<QList<RatingFrame>> readRatingFrames(const QString &filePath);

// W-RATING, TXXX:RATING: the values of the ID3v2 TXXX frames described RATING (any letters) that
// read as a rating, in order (MP3, WAV). Nothing for a file that is not of the ID3v2 family or
// cannot be read; an empty list for one with no such frame.
std::optional<QStringList> readRatingTexts(const QString &filePath);

// W-RATING: the POPM byte written for a star rating (0.5 to 5 in halves).
// Returns 0 for anything else.
int popmFromRating(double stars);

}
