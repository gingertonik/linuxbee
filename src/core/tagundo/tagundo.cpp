#include "tagundo/tagundo.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include <memory>
#include <optional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "remote/guard.h"
#include "remote/remote.h"
#include "tags/catalogue.h"
#include "tags/storageentries.h"
#include "tags/tagwriter_p.h"
#include "tags/wholetags.h"

// Contract: docs/spec/tag-undo.md (UN-RECORD, UN-PUTBACK, UN-STEP, UN-SAME, UN-MOVED,
// UN-RATING, UN-RAW, UN-WHOLE-TAG).
namespace linuxbee {

namespace {

// What one kept picture was, without its bytes: those are in a file of the
// scratch folder, named by a hash of them.
struct KeptPicture {
    QString type;
    QString mimeType;
    QString description;
    QString fileName;
};

// UN-SAME: what a file is, as `stat` says it: device, inode, size and modification time
// (with the nanoseconds).
struct Identity {
    quint64 device = 0;
    quint64 inode = 0;
    qint64 size = 0;
    qint64 seconds = 0;
    qint64 nanoseconds = 0;

    bool operator==(const Identity &other) const
    {
        return device == other.device && inode == other.inode && size == other.size
            && seconds == other.seconds && nanoseconds == other.nanoseconds;
    }
};

// What is at `path` now. Nothing when `stat` finds nothing there.
std::optional<Identity> identityOf(const QString &path)
{
    struct stat info { };
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return std::nullopt;
    Identity identity;
    identity.device = quint64(info.st_dev);
    identity.inode = quint64(info.st_ino);
    identity.size = qint64(info.st_size);
    identity.seconds = qint64(info.st_mtim.tv_sec);
    identity.nanoseconds = qint64(info.st_mtim.tv_nsec);
    return identity;
}

// What the entries one file's changes named held before the first write that named them.
struct KeptFile {
    QString path;
    // The file as the last write of the step left it. Nothing when it could not be read.
    std::optional<Identity> identity;
    QMap<QString, QStringList> fields;
    QMap<QString, QStringList> other;
    std::optional<QList<KeptPicture>> pictures;
    // UN-RATING: every POPM frame as it was, when the change named Rating on an ID3v2 file.
    std::optional<QList<RatingFrame>> ratingFrames;
    // UN-RAW: for each key that could be kept by name, the entries of the file that read into it,
    // as the file had them before the first write that named the key.
    tags::StorageEntries entries;
    // Every key a write asked for entries of, kept or not: a later write of the step keeps nothing
    // for them, whatever the file holds by then.
    QSet<QString> asked;
    // UN-WHOLE-TAG: an MP3's APEv2 tag and a WAV's INFO chunk as their bytes were before the first
    // write of the step (empty: none), and the ID of the chunk that followed the INFO chunk.
    std::optional<QByteArray> apeTag;
    std::optional<QByteArray> infoChunk;
    QByteArray infoBefore;
    // UN-WHOLE-TAG round 2 (w02): the file had no ID3v2 tag before the first write of the step, as
    // the reader showed it (MP3 and WAV only; nothing for another kind of file).
    std::optional<bool> hadNoId3v2;
    // UN-ID3V1: an MP3 had an ID3v1 tag before the step's first write to it, as the reader's tag
    // kinds showed (nothing for another kind of file).
    std::optional<bool> hadId3v1;
    // UN-WHOLE-TAG round 5: every field the reader showed before the step's first write; the trial
    // of the put-back must show them again.
    std::optional<QMap<QString, QStringList>> shown;
};

struct Step {
    QString name;
    QList<KeptFile> files;

    KeptFile *find(const QString &path)
    {
        for (KeptFile &file : files) {
            if (file.path == path)
                return &file;
        }
        return nullptr;
    }
};

// UN-RECORD, the second names: the key family of a file, as the writer takes it (W-TABLE).
tags::KeyFamily familyOf(const QString &format)
{
    if (format == QLatin1String("mp3") || format == QLatin1String("wav"))
        return tags::KeyFamily::Id3v2;
    if (format == QLatin1String("flac") || format == QLatin1String("ogg")
        || format == QLatin1String("opus") || format == QLatin1String("spx"))
        return tags::KeyFamily::Vorbis;
    return tags::KeyFamily::Mp4Ape;
}

// UN-RECORD, the second names: the fields whose keys a change of `field` takes out. A number and
// its count go together (W-NUMBERS).
QStringList fieldsWithPartner(const QString &field)
{
    if (field == QLatin1String("Track#") || field == QLatin1String("Track Count"))
        return { QStringLiteral("Track#"), QStringLiteral("Track Count") };
    if (field == QLatin1String("Disc#") || field == QLatin1String("Disc Count"))
        return { QStringLiteral("Disc#"), QStringLiteral("Disc Count") };
    return { field };
}

// UN-WHOLE-TAG: whether the step keeps a non-empty APEv2 tag or INFO chunk for the file.
bool keepsAWholeTag(const KeptFile &file)
{
    return (file.apeTag && !file.apeTag->isEmpty())
        || (file.infoChunk && !file.infoChunk->isEmpty());
}

// A file written twice keeps, for each entry, what it held before the first write that named it:
// `there` is what the step held, `kept` what a later write found. The file's identity is the last
// write's, and is set by the caller.
void keepFromLaterWrite(KeptFile &there, const KeptFile &kept)
{
    for (auto it = kept.fields.cbegin(); it != kept.fields.cend(); ++it) {
        if (!there.fields.contains(it.key()))
            there.fields.insert(it.key(), it.value());
    }
    for (auto it = kept.other.cbegin(); it != kept.other.cend(); ++it) {
        if (!there.other.contains(it.key()))
            there.other.insert(it.key(), it.value());
    }
    if (kept.pictures && !there.pictures)
        there.pictures = kept.pictures;
    if (kept.ratingFrames && !there.ratingFrames)
        there.ratingFrames = kept.ratingFrames;
    // UN-RAW: a key is kept by the first write that asks for it, kept or not.
    for (auto it = kept.entries.cbegin(); it != kept.entries.cend(); ++it) {
        if (!there.asked.contains(it.key()))
            there.entries.insert(it.key(), it.value());
    }
    there.asked.unite(kept.asked);
    // UN-WHOLE-TAG: kept as the first write of the step found it.
    if (kept.apeTag && !there.apeTag)
        there.apeTag = kept.apeTag;
    if (kept.infoChunk && !there.infoChunk) {
        there.infoChunk = kept.infoChunk;
        there.infoBefore = kept.infoBefore;
    }
    if (kept.hadNoId3v2 && !there.hadNoId3v2)
        there.hadNoId3v2 = kept.hadNoId3v2;
    // UN-ID3V1: as the first write of the step found it.
    if (kept.hadId3v1 && !there.hadId3v1)
        there.hadId3v1 = kept.hadId3v1;
    if (kept.shown && !there.shown)
        there.shown = kept.shown;
}

// UN-PUTBACK: what Undo writes to put one file back, without its pictures (they are the caller's:
// they come from files of the scratch folder). The trial of the first write and Undo build their
// changes here, so the two cannot differ.
TagChanges putBackOf(const KeptFile &file)
{
    TagChanges change;
    change.fields = file.fields;
    change.other = file.other;
    change.ratingFrames = file.ratingFrames;
    change.entries = file.entries; // UN-RAW
    change.apeTag = file.apeTag; // UN-WHOLE-TAG
    change.infoChunk = file.infoChunk;
    change.infoBefore = file.infoBefore;
    // w02: no ID3v2 tag before, and an APEv2 tag or INFO chunk: the one the change made goes.
    change.noId3v2 = file.hadNoId3v2.value_or(false) && keepsAWholeTag(file);
    change.putBack = true; // UN-PUTBACK
    return change;
}

WriteResult refused(const QString &problem)
{
    WriteResult result;
    result.status = WriteResult::Status::Failed;
    result.problems = QStringList({ problem });
    return result;
}

// UN-RECORD step 5: appends `lines` (each a complete JSON object and a line break) to the list
// and forces them to the disk. The list is opened without following a link, and must be a plain
// file. A list that is new gets its folder's entry forced too. False when any step failed.
bool appendToList(const QString &list, const QByteArray &lines)
{
    const QByteArray name = QFile::encodeName(list);
    struct stat before { };
    const bool existed = ::lstat(name.constData(), &before) == 0;
    const int fd = ::open(name.constData(),
        O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    struct stat info { };
    bool ok = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode);
    for (qsizetype done = 0; ok && done < lines.size();) {
        const ssize_t put = ::write(fd, lines.constData() + done, size_t(lines.size() - done));
        if (put < 0)
            ok = false;
        else
            done += qsizetype(put);
    }
    ok = ok && undoIo().fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    if (ok && !existed) {
        const QByteArray folder = QFile::encodeName(QFileInfo(list).absolutePath());
        const int dir = ::open(folder.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir < 0)
            return false;
        ok = undoIo().fsync(dir) == 0;
        ::close(dir);
    }
    return ok;
}

// UN-RECORD step 5: forces a folder's entries to the disk. False when it could not be forced.
bool syncFolder(const QString &folder)
{
    const int dir
        = ::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return false;
    const bool ok = undoIo().fsync(dir) == 0;
    ::close(dir);
    return ok;
}

}

struct TagUndo::Private {
    QString scratch;
    QString list; // UN-RECORD step 5: the list of kept pictures; empty means none
    bool open = false;
    bool writeId3v1 = true; // W-ID3V1-PREF: the step's own writes keep an ID3v1 tag in an MP3
    Step pending; // the step being made between begin and end
    Step committed; // the step undo would take back
    QSet<QString> made; // picture files this object made in the scratch folder, by name
    bool parentForced = false; // UN-RECORD step 5: the folder holding the scratch folder is forced

    QSet<QString> referenced() const;
    void sweep();
    std::optional<QString> keepPicture(const QByteArray &data);
    bool restorePicture(const KeptPicture &kept, Picture *out) const;
};

// The picture files that a step still names.
QSet<QString> TagUndo::Private::referenced() const
{
    QSet<QString> names;
    for (const Step *step : { &pending, &committed }) {
        for (const KeptFile &file : step->files) {
            if (!file.pictures)
                continue;
            for (const KeptPicture &picture : *file.pictures)
                names.insert(picture.fileName);
        }
    }
    return names;
}

// Removes the files this object made that no step names any more. Nothing
// else in the folder is looked at, and the folder is left.
void TagUndo::Private::sweep()
{
    const QSet<QString> needed = referenced();
    const QSet<QString> mine = made;
    for (const QString &name : mine) {
        if (needed.contains(name))
            continue;
        QFile::remove(QDir(scratch).filePath(name));
        made.remove(name);
    }
}

// Puts one picture's bytes in a file named by their hash, unless it is there
// already. Returns the file's name, or nothing when it could not be kept.
std::optional<QString> TagUndo::Private::keepPicture(const QByteArray &data)
{
    const QString name
        = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".picture");
    if (made.contains(name))
        return name; // this object made it, for this or the other step
    const QDir folder(scratch);
    if (QFileInfo(scratch).isSymLink())
        return std::nullopt;
    if (!folder.exists()) {
        if (!QDir().mkpath(scratch))
            return std::nullopt;
    }
    // UN-RECORD step 5: the folder the scratch folder is made in is forced, so the scratch
    // folder's name is on the disk before the writer; with no list nothing else forces it. A
    // forcing that failed is tried again by every later call, until one has succeeded.
    if (!parentForced) {
        if (!syncFolder(QFileInfo(scratch).absolutePath()))
            return std::nullopt;
        parentForced = true;
    }
    if (!QFileInfo(scratch).isDir())
        return std::nullopt;
    const QString target = folder.filePath(name);
    QFile file(target);
    // NewOnly: never writes over a name that is there, a link included.
    if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        made.insert(
            name); // a file this object made from here on, so a failed write below is cleaned up
        bool wrote = file.write(data) == data.size() && file.flush();
        // UN-RECORD step 5, on the disk first: the picture file, then the folder that holds its
        // name.
        wrote = wrote && undoIo().fsync(file.handle()) == 0;
        file.close();
        wrote = wrote && syncFolder(scratch);
        if (!wrote || file.error() != QFileDevice::NoError
            || QFileInfo(target).size() != data.size()) {
            QFile::remove(target);
            made.remove(name);
            return std::nullopt;
        }
        return name;
    }
    // Somebody else's file has the name: usable, and not ours to remove, only when it holds these
    // very bytes.
    const QFileInfo info(target);
    if (info.isSymLink() || !info.isFile() || info.size() != data.size())
        return std::nullopt;
    QFile existing(target);
    if (!existing.open(QIODevice::ReadOnly) || existing.readAll() != data)
        return std::nullopt;
    // UN-RECORD step 5: used and forced like a file this made (the file, then the folder), and
    // left where it is when that fails.
    if (undoIo().fsync(existing.handle()) != 0 || !syncFolder(scratch))
        return std::nullopt;
    return name;
}

bool TagUndo::Private::restorePicture(const KeptPicture &kept, Picture *out) const
{
    QFile file(QDir(scratch).filePath(kept.fileName));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    out->data = file.readAll();
    if (out->data.size() != file.size())
        return false;
    out->type = kept.type;
    out->mimeType = kept.mimeType;
    out->description = kept.description;
    out->byteCount = out->data.size();
    return true;
}

TagUndo::TagUndo(const QString &scratchFolder, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->scratch = scratchFolder;
}

TagUndo::~TagUndo()
{
    d->pending = Step();
    d->committed = Step();
    d->sweep();
    delete d;
}

// UN-RECORD step 5.
void TagUndo::setList(const QString &path)
{
    d->list = path;
}

void TagUndo::begin(const QString &name)
{
    if (d->open)
        end();
    d->open = true;
    d->pending = Step();
    d->pending.name = name;
}

// W-ID3V1-PREF.
void TagUndo::setWriteId3v1(bool on)
{
    d->writeId3v1 = on;
}

WriteResult TagUndo::write(const QString &path, const TagChanges &changes, const Writer &writer)
{
    // RM-GUARD: a remote track is refused before anything else: the writer is never asked and no
    // file is recorded.
    if (remote::claimsRemote(path) || remote::leadsToKeptCopy(path)) {
        WriteResult guarded;
        guarded.status = WriteResult::Status::NotWritable;
        guarded.problems = QStringList { remote::guardWords() };
        return guarded;
    }
    // W-ID3V1-PREF: the write with no step open, and the step's own, use the setter's value. A
    // caller's own writer is left as it is.
    WriteOptions ownOptions;
    ownOptions.writeId3v1 = d->writeId3v1;
    const auto save
        = [&] { return writer ? writer(path, changes) : writeTags(path, changes, ownOptions); };
    if (!d->open)
        return save();

    // Make ready everything that is to be kept, before the writer is called.
    ReadOptions options;
    options.pictures
        = changes.pictures.has_value(); // picture data is read only for a change of pictures
    options.pictureData = options.pictures;
    const ReadResult before = readTags(path, options);
    if (before.status != ReadResult::Status::Ok)
        return refused(QStringLiteral("the earlier tags could not be read"));

    KeptFile kept;
    kept.path = path;
    kept.shown = before.tags.fields;
    for (auto it = changes.fields.cbegin(); it != changes.fields.cend(); ++it)
        kept.fields.insert(it.key(), before.tags.fields.value(it.key()));
    for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it)
        kept.other.insert(it.key(), before.tags.other.value(it.key()));
    // UN-RECORD, the second names: the save of a field takes out every other key the field is
    // read from (W-ONEHOME), so each the file had is kept, with its values, beside the field.
    const tags::KeyFamily family = familyOf(before.tags.format);
    for (auto it = changes.fields.cbegin(); it != changes.fields.cend(); ++it) {
        for (const QString &field : fieldsWithPartner(it.key())) {
            for (const QString &key : tags::readKeys(field, family)) {
                if (before.tags.other.contains(key) && !kept.other.contains(key))
                    kept.other.insert(key, before.tags.other.value(key));
            }
        }
    }
    // UN-RAW: the entries that read into each key the change names (those of a field's keys, and of
    // its pair), as the file has them, by their names. A key whose entries cannot be kept by name,
    // or a file this does not cover, is kept by values alone, as before.
    {
        QStringList keys;
        for (auto it = changes.fields.cbegin(); it != changes.fields.cend(); ++it) {
            for (const QString &field : fieldsWithPartner(it.key()))
                keys.append(tags::readKeys(field, family));
            // A rating is the text of a RATING entry (TXXX:RATING in ID3v2: 2g-rating-txxx); the
            // POPM frames stay UN-RATING's.
            if (it.key() == QLatin1String("Rating"))
                keys.append(QStringLiteral("RATING"));
        }
        for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it)
            keys.append(it.key().toUpper());
        keys.removeDuplicates();
        for (const QString &key : std::as_const(keys))
            kept.asked.insert(key);
        if (!keys.isEmpty()) {
            if (const std::optional<tags::StorageEntries> entries
                = tags::readStorageEntries(path, keys))
                kept.entries = *entries;
        }
        // UN-RAW 1: a field is kept by entries whole, or by values. When any key of a field (with
        // its pair's), or an `other` key, is missing from the entries, it could not be kept by
        // name, so every key of that group is kept by values alone.
        const auto keepWholeOrNot = [&](const QStringList &group) {
            bool whole = true;
            for (const QString &key : group)
                whole = whole && kept.entries.contains(key);
            if (whole)
                return;
            for (const QString &key : group)
                kept.entries.remove(key);
        };
        for (auto it = changes.fields.cbegin(); it != changes.fields.cend(); ++it) {
            QStringList group;
            for (const QString &field : fieldsWithPartner(it.key()))
                group.append(tags::readKeys(field, family));
            if (it.key() == QLatin1String("Rating"))
                group.append(QStringLiteral("RATING"));
            keepWholeOrNot(group);
        }
        for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it)
            keepWholeOrNot({ it.key().toUpper() });
    }
    // UN-RAW, rule (a): where an ID3v2 Rating change could not keep the TXXX:RATING text by name,
    // it is kept by its values, as RATING in other, and the put-back writes it back.
    if (changes.fields.contains(QStringLiteral("Rating"))
        && !kept.entries.contains(QStringLiteral("RATING"))
        && !kept.other.contains(QStringLiteral("RATING"))) {
        if (const std::optional<QStringList> texts = readRatingTexts(path);
            texts && !texts->isEmpty())
            kept.other.insert(QStringLiteral("RATING"), *texts);
    }
    // UN-WHOLE-TAG: an MP3's APEv2 tag and a WAV's INFO chunk, by their bytes, before the writer
    // is called. Where that cannot be done, the writer is not called.
    if (before.tags.format == QLatin1String("mp3")) {
        const tags::KeptWhole whole = tags::keepApeTag(path);
        if (!whole.ok)
            return refused(
                QStringLiteral("the earlier APEv2 tag could not be kept: ") + whole.problem);
        kept.apeTag = whole.bytes;
    } else if (before.tags.format == QLatin1String("wav")) {
        const tags::KeptWhole whole = tags::keepInfoChunk(path);
        if (!whole.ok)
            return refused(
                QStringLiteral("the earlier INFO chunk could not be kept: ") + whole.problem);
        kept.infoChunk = whole.bytes;
        kept.infoBefore = whole.before;
    }
    // UN-ID3V1: whether the MP3 had an ID3v1 tag, from the reader's tag kinds, before this write.
    if (before.tags.format == QLatin1String("mp3"))
        kept.hadId3v1 = before.tags.tagTypes.contains(QStringLiteral("ID3v1"));
    if (before.tags.format == QLatin1String("mp3") || before.tags.format == QLatin1String("wav")) {
        bool hasId3v2 = false;
        for (const QString &type : before.tags.tagTypes)
            hasId3v2 = hasId3v2 || type.startsWith(QLatin1String("ID3v2"));
        // Judged by the tag's frames, not by its presence: the tag library reports an ID3v2 tag
        // for any ID3 chunk, empty or junk ones too, and such a file is put back as one with none.
        kept.hadNoId3v2 = !hasId3v2 || id3v2TagHoldsNoFrame(path);
        // A real ID3v2 tag behind the empty first one would go at Undo, which takes out every ID3v2
        // tag where there was none: a doubt, and a doubt is a refusal at the first write.
        const bool wholeKept = (kept.apeTag && !kept.apeTag->isEmpty())
            || (kept.infoChunk && !kept.infoChunk->isEmpty());
        if (*kept.hadNoId3v2 && wholeKept && tags::id3v2StandsBehindTheFirst(path))
            return refused(QStringLiteral("an ID3v2 tag stands behind the file's first one, and "
                                          "Undo could not give it back"));
    }
    // UN-RATING: the frames themselves, not the stars they read as.
    if (changes.fields.contains(QStringLiteral("Rating")) || changes.ratingFrames)
        kept.ratingFrames = readRatingFrames(path);
    if (changes.pictures) {
        QList<KeptPicture> pictures;
        for (const Picture &picture : before.tags.pictures) {
            const std::optional<QString> fileName = d->keepPicture(picture.data);
            if (!fileName) {
                d->sweep();
                return refused(QStringLiteral("the earlier pictures could not be kept"));
            }
            pictures.append({ picture.type, picture.mimeType, picture.description, *fileName });
        }
        // UN-RECORD step 5: a file whose pictures a step already holds gets no new line; what
        // this write kept for it is not what the step keeps.
        const KeptFile *held = d->pending.find(path);
        if (!d->list.isEmpty() && !pictures.isEmpty() && !(held && held->pictures)) {
            QByteArray text;
            for (const KeptPicture &picture : pictures) {
                QJsonObject line;
                line.insert(QStringLiteral("path"), path);
                line.insert(QStringLiteral("picture"), picture.fileName);
                line.insert(QStringLiteral("type"), picture.type);
                line.insert(QStringLiteral("mime"), picture.mimeType);
                line.insert(QStringLiteral("description"), picture.description);
                text += QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n';
            }
            // A list that cannot be written is a picture that cannot be kept.
            if (!appendToList(d->list, text)) {
                d->sweep();
                return refused(QStringLiteral("the earlier pictures could not be kept"));
            }
        }
        kept.pictures = pictures;
    }

    // What the step will keep for the file once this write is made (UN-WHOLE-TAG round 5): the
    // earlier writes' entries, then what this one found.
    KeptFile merged = kept;
    if (const KeptFile *there = d->pending.find(path)) {
        merged = *there;
        keepFromLaterWrite(merged, kept);
    }

    // UN-WHOLE-TAG round 5: where the step keeps a whole APEv2 tag or INFO chunk, this write is
    // made only when the Undo that would follow it, tried first on the save's own copy, gives the
    // file back. The trial runs at the moment the copy is complete and before it replaces the file.
    // A caller's own writer is left as it is.
    QString trialWords;
    WriteOptions writeOptions = ownOptions;
    // Kept here, not inside the `if`: the hook runs inside writeTags, after the block has ended.
    const bool mp3 = before.tags.format == QLatin1String("mp3");
    const QByteArray wholeKept = (mp3 ? merged.apeTag : merged.infoChunk).value_or(QByteArray());
    const TagChanges putBack = putBackOf(merged);
    const QMap<QString, QStringList> shown = merged.shown.value_or(before.tags.fields);
    if (!writer && keepsAWholeTag(merged)) {
        writeOptions.beforeReplace = [&](const QString &copy) {
            trialWords = tryThePutBack(copy, path, putBack, shown, wholeKept);
            return trialWords.isEmpty();
        };
    }
    WriteResult result = writer ? writer(path, changes) : writeTags(path, changes, writeOptions);
    if (result.status == WriteResult::Status::Failed && !trialWords.isEmpty())
        result = refused(QStringLiteral("the change is not made: ") + trialWords);
    if (result.status != WriteResult::Status::Ok) {
        d->sweep(); // nothing is kept for it, so the picture files made for it go
        return result;
    }
    // UN-SAME: what the file is, straight after the write the step keeps it for.
    merged.identity = identityOf(path); // as the last write left it

    if (KeptFile *there = d->pending.find(path)) {
        *there = merged;
        d->sweep();
        return result;
    }
    // The first file kept in a new step forgets the step before it.
    if (d->pending.files.isEmpty())
        d->committed = Step();
    d->pending.files.append(merged);
    d->sweep();
    return result;
}

void TagUndo::end()
{
    if (!d->open)
        return;
    d->open = false;
    if (d->pending.files.isEmpty()) {
        d->pending = Step(); // kept nothing: the earlier step stays as it was
        return;
    }
    d->committed = d->pending;
    d->pending = Step();
    emit changed();
}

bool TagUndo::canUndo() const
{
    return !d->open && !d->committed.files.isEmpty();
}

QString TagUndo::name() const
{
    return canUndo() ? d->committed.name : QString();
}

QStringList TagUndo::paths() const
{
    QStringList paths;
    if (!canUndo())
        return paths;
    for (const KeptFile &file : d->committed.files)
        paths.append(file.path);
    return paths;
}

TagUndo::Outcome TagUndo::undo(const Writer &writer)
{
    Outcome outcome;
    if (!canUndo())
        return outcome;
    const Step step = d->committed;
    // UN-KEEP: what is left of the step, each file as it was kept and in its order.
    Step left;
    left.name = step.name;
    for (const KeptFile &file : step.files) {
        // UN-SAME: something at the path that is not the file that was edited is not written to.
        // Nothing at the path goes to the writer as before, which fails.
        if (const std::optional<Identity> now = identityOf(file.path)) {
            if (!file.identity || !(*now == *file.identity)) {
                outcome.changed.append(file.path);
                left.files.append(file);
                continue;
            }
        }
        TagChanges change = putBackOf(file);
        bool ready = true;
        if (file.pictures) {
            QList<Picture> pictures;
            for (const KeptPicture &kept : *file.pictures) {
                Picture picture;
                if (!d->restorePicture(kept, &picture)) {
                    ready = false;
                    break;
                }
                pictures.append(picture);
            }
            change.pictures = pictures;
        }
        // A picture that cannot be read back is not written over the file: the file is named as
        // failed.
        // UN-WHOLE-TAG round 6: where the file keeps a whole APEv2 tag or INFO chunk and no
        // caller's writer was given, Undo checks its own copy before its own swap, as the trial
        // does: the fields the file showed, and nothing lost outside the tags, judged against the
        // file as it is now. The hook holds everything by value (the words in a shared string),
        // so it needs nothing of this scope.
        const auto words = std::make_shared<QString>();
        WriteOptions checkOwnCopy;
        // UN-ID3V1: the put-back writes the ID3v1 tag the file had, or none, whatever the setter
        // says. A file with nothing kept (not an MP3) keeps the default, which no other kind reads.
        checkOwnCopy.writeId3v1 = file.hadId3v1.value_or(true);
        if (!writer && keepsAWholeTag(file)) {
            const QString now = file.path;
            const std::optional<QMap<QString, QStringList>> shown = file.shown;
            const QByteArray whole = (file.apeTag && !file.apeTag->isEmpty())
                ? *file.apeTag
                : file.infoChunk.value_or(QByteArray());
            checkOwnCopy.beforeReplace = [words, now, shown, whole](const QString &copy) {
                ReadOptions options;
                options.pictures = false;
                options.pictureData = false;
                const ReadResult read = readTags(copy, options);
                if (read.status != ReadResult::Status::Ok) {
                    *words = QStringLiteral("the file Undo gives back could not be read");
                    return false;
                }
                if (shown && read.tags.fields != *shown) {
                    *words
                        = QStringLiteral("Undo would not show the fields the file showed before");
                    return false;
                }
                const QString lost = tags::lostOutsideTheTags(now, copy, whole);
                if (!lost.isEmpty()) {
                    *words = QStringLiteral("Undo would lose what is outside the tags: ") + lost;
                    return false;
                }
                return true;
            };
        }
        WriteResult result = !ready
            ? refused(QStringLiteral("the earlier pictures could not be read"))
            : (writer ? writer(file.path, change) : writeTags(file.path, change, checkOwnCopy));
        if (result.status == WriteResult::Status::Failed && !words->isEmpty())
            result = refused(QStringLiteral("Undo is not made: ") + *words);
        if (result.ok()) {
            outcome.restored.append(file.path);
            // UN-RECORD step 5: told after the file has its pictures back. A list that cannot be
            // written now changes nothing: the file is put back, and the line is only a record.
            if (!d->list.isEmpty() && file.pictures && !file.pictures->isEmpty()) {
                QJsonObject line;
                line.insert(QStringLiteral("restored"), file.path);
                appendToList(d->list, QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n');
            }
        } else {
            outcome.failed.append(file.path);
            // LOCK-WHOLE: a write that gave words says the first of them.
            if (!result.problems.isEmpty())
                outcome.reasons.insert(file.path, result.problems.first());
            left.files.append(file);
        }
    }
    // A file put back leaves the step; with none left, the step is forgotten.
    d->committed = left.files.isEmpty() ? Step() : left;
    d->sweep();
    emit changed();
    return outcome;
}

// UN-MOVED: every file of the pending and of the committed step whose path is a key gets the new
// path. Where the file at the new path has the size that was kept, what it is is taken from
// there (a move to another disk is a copy, and a copy is another inode); where not, nothing is
// taken, and UN-SAME finds it changed.
void TagUndo::moved(const QHash<QString, QString> &oldToNew)
{
    if (oldToNew.isEmpty())
        return;
    bool pathsChanged = false;
    for (Step *step : { &d->pending, &d->committed }) {
        for (KeptFile &file : step->files) {
            const auto it = oldToNew.constFind(file.path);
            if (it == oldToNew.constEnd())
                continue;
            file.path = it.value();
            if (step == &d->committed)
                pathsChanged = true;
            const std::optional<Identity> there = identityOf(file.path);
            if (there && file.identity && there->size == file.identity->size)
                file.identity = there;
        }
    }
    if (pathsChanged)
        emit changed();
}

UndoIo::UndoIo()
    : fsync([](int fd) { return ::fsync(fd); })
{
}

UndoIo &undoIo()
{
    static UndoIo io;
    return io;
}

}
