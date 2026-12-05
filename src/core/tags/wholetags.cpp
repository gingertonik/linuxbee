#include "tags/wholetags.h"

#include <QFile>
#include <QList>
#include <QSet>
#include <QtEndian>

#include <algorithm>
#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <infotag.h>
#include <tbytevector.h>
#include <tfilestream.h>
#include <tpropertymap.h>
#include <tstring.h>
#include <wavfile.h>

// Contract: docs/spec/tag-undo.md (UN-WHOLE-TAG).
namespace linuxbee::tags {

namespace {

// More than this is not kept in memory: a tag this large is a doubt.
constexpr qint64 kMostKept = qint64(64) * 1024 * 1024;
constexpr qint64 kBlock = qint64(1) * 1024 * 1024;

// An open file and its size at the time it was opened.
struct Open {
    int fd = -1;
    qint64 size = 0;

    Open(const QString &path, bool write)
    {
        const int flags = (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | (write ? O_NOFOLLOW : 0);
        fd = ::open(QFile::encodeName(path).constData(), flags);
        if (fd < 0)
            return;
        struct stat info { };
        if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
            ::close(fd);
            fd = -1;
            return;
        }
        size = qint64(info.st_size);
    }
    ~Open()
    {
        if (fd >= 0)
            ::close(fd);
    }
    Open(const Open &) = delete;
    Open &operator=(const Open &) = delete;
    bool ok() const { return fd >= 0; }
};

bool readAt(int fd, char *into, qint64 count, qint64 at)
{
    qint64 done = 0;
    while (done < count) {
        const ssize_t got = ::pread(fd, into + done, size_t(count - done), off_t(at + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return false;
        done += qint64(got);
    }
    return true;
}

bool writeAt(int fd, const char *from, qint64 count, qint64 at)
{
    qint64 done = 0;
    while (done < count) {
        const ssize_t put = ::pwrite(fd, from + done, size_t(count - done), off_t(at + done));
        if (put < 0 && errno == EINTR)
            continue;
        if (put <= 0)
            return false;
        done += qint64(put);
    }
    return true;
}

bool readBytes(int fd, qint64 size, qint64 at, qint64 count, QByteArray *out)
{
    if (at < 0 || count < 0 || count > kMostKept || at > size || count > size - at)
        return false;
    out->resize(qsizetype(count));
    return count == 0 || readAt(fd, out->data(), count, at);
}

// Replaces `removeLen` bytes at `start` with `data`, moving what follows. The caller has kept
// `fileSize` current. False when any step failed (the file is then in doubt).
bool splice(int fd, qint64 fileSize, qint64 start, qint64 removeLen, const QByteArray &data)
{
    if (start < 0 || removeLen < 0 || start > fileSize || removeLen > fileSize - start)
        return false;
    const qint64 put = qint64(data.size());
    const qint64 delta = put - removeLen;
    const qint64 tailStart = start + removeLen;
    QByteArray block;
    if (delta > 0) {
        if (::ftruncate(fd, off_t(fileSize + delta)) != 0)
            return false;
        // Growing: the last block first, so nothing is written over what is still to move.
        for (qint64 end = fileSize; end > tailStart;) {
            const qint64 n = std::min(kBlock, end - tailStart);
            block.resize(qsizetype(n));
            if (!readAt(fd, block.data(), n, end - n)
                || !writeAt(fd, block.constData(), n, end - n + delta))
                return false;
            end -= n;
        }
    } else if (delta < 0) {
        // Shrinking: the first block first.
        for (qint64 at = tailStart; at < fileSize;) {
            const qint64 n = std::min(kBlock, fileSize - at);
            block.resize(qsizetype(n));
            if (!readAt(fd, block.data(), n, at) || !writeAt(fd, block.constData(), n, at + delta))
                return false;
            at += n;
        }
        if (::ftruncate(fd, off_t(fileSize + delta)) != 0)
            return false;
    }
    return data.isEmpty() || writeAt(fd, data.constData(), put, start);
}

// ---- APEv2 ----------------------------------------------------------------------------------

struct ApeSpot {
    bool ok = false; // false: a doubt
    qint64 start = 0;
    qint64 end = 0; // start == end: none
    QString problem;
};

// The APEv2 tag whose footer ends at `end` (round 3: also a tag in front of the last one).
ApeSpot findApeEndingAt(int fd, qint64 size, qint64 end)
{
    ApeSpot spot;
    if (end < 32) {
        spot.ok = true;
        spot.start = spot.end = end;
        return spot;
    }
    QByteArray footer;
    if (!readBytes(fd, size, end - 32, 32, &footer))
        return spot;
    if (footer.left(8) != "APETAGEX") {
        spot.ok = true;
        spot.start = spot.end = end;
        return spot;
    }
    const qint64 tagSize = qint64(qFromLittleEndian<quint32>(footer.constData() + 12));
    const quint32 flags = qFromLittleEndian<quint32>(footer.constData() + 20);
    const bool header = (flags & 0x80000000u) != 0;
    const qint64 total = tagSize + (header ? 32 : 0);
    if (tagSize < 32 || total > end || total > kMostKept) {
        spot.problem = QStringLiteral("its length does not fit the file");
        return spot;
    }
    const qint64 start = end - total;
    // A tag that would reach into the ID3v2 tag at the start of the file is a doubt: the tag
    // library does not see it so, and the put-back would not find it again in the copy.
    QByteArray id3;
    if (size >= 10 && readBytes(fd, size, 0, 10, &id3) && id3.startsWith("ID3")) {
        const auto b = [&](int i) { return qint64(quint8(id3.at(i)) & 0x7f); };
        const qint64 id3End = 10 + ((b(6) << 21) | (b(7) << 14) | (b(8) << 7) | b(9))
            + ((quint8(id3.at(5)) & 0x10) ? 10 : 0);
        if (start < id3End) {
            spot.problem = QStringLiteral("it reaches into the ID3v2 tag");
            return spot;
        }
    }
    if (header) {
        QByteArray first;
        if (!readBytes(fd, size, start, 8, &first) || first != "APETAGEX") {
            spot.problem = QStringLiteral("its header is not where its footer says");
            return spot;
        }
    }
    spot.ok = true;
    spot.start = start;
    spot.end = end;
    return spot;
}

// The APEv2 tag of an MP3: from its footer at the end of the file, before an ID3v1 tag.
ApeSpot findApe(int fd, qint64 size)
{
    qint64 end = size;
    QByteArray head;
    if (size >= 128) {
        if (!readBytes(fd, size, size - 128, 3, &head))
            return ApeSpot();
        if (head == "TAG")
            end -= 128;
    }
    return findApeEndingAt(fd, size, end);
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// One item of an APEv2 tag, by the format: size, flags, key, a NUL, the value.
struct ApeItem {
    qint64 at = 0; // in the tag's bytes
    qint64 span = 0;
    QByteArray key;
    int type = 0; // flags bits 1-2: 0 text, 1 binary, 2 a link
};

// The items of a whole APEv2 tag (an optional header, the items, a footer). False when they cannot
// be read: the footer, the sizes or the count do not fit the bytes.
bool apeItemsOf(const QByteArray &tag, QList<ApeItem> *items)
{
    if (tag.size() < 32 || tag.mid(tag.size() - 32, 8) != "APETAGEX")
        return false;
    const char *footer = tag.constData() + tag.size() - 32;
    const qint64 tagSize = qint64(qFromLittleEndian<quint32>(footer + 12));
    const quint32 count = qFromLittleEndian<quint32>(footer + 16);
    const bool header = (qFromLittleEndian<quint32>(footer + 20) & 0x80000000u) != 0;
    const qint64 headerLen = header ? 32 : 0;
    if (tagSize < 32 || tagSize + headerLen != qint64(tag.size()))
        return false;
    if (header && tag.left(8) != "APETAGEX")
        return false;
    const qint64 end = qint64(tag.size()) - 32;
    qint64 at = headerLen;
    for (quint32 i = 0; i < count; ++i) {
        if (end - at < 9)
            return false;
        const qint64 length = qint64(qFromLittleEndian<quint32>(tag.constData() + at));
        const quint32 flags = qFromLittleEndian<quint32>(tag.constData() + at + 4);
        const qsizetype nul = tag.indexOf('\0', qsizetype(at + 8));
        if (nul < 0 || qint64(nul) >= end)
            return false;
        const qint64 next = qint64(nul) + 1 + length;
        if (next > end)
            return false;
        ApeItem item;
        item.at = at;
        item.span = next - at;
        item.key = tag.mid(qsizetype(at + 8), qsizetype(nul - (at + 8)));
        item.type = int((flags >> 1) & 3u);
        items->append(item);
        at = next;
    }
    return at == end;
}

// A picture item: a binary item whose key begins `Cover Art`, in any case (R-PICTURES).
bool isApePicture(const ApeItem &item)
{
    return item.type == 1 && item.key.left(9).toLower() == "cover art";
}

// A text item the reader takes by its key: 2 to 255 characters of printable ASCII.
bool isApeReadText(const ApeItem &item)
{
    if (item.type != 0 || item.key.size() < 2 || item.key.size() > 255)
        return false;
    // LOCK-WHOLE: the tag library refuses these keys, in any case (apetag.cpp `isKeyValid`).
    const QByteArray upper = item.key.toUpper();
    if (upper == "ID3" || upper == "TAG" || upper == "OGGS" || upper == "MP+")
        return false;
    return std::all_of(item.key.cbegin(), item.key.cend(),
        [](char c) { return quint8(c) >= 0x20 && quint8(c) <= 0x7e; });
}

// ---- RIFF -----------------------------------------------------------------------------------

struct Chunk {
    qint64 at = 0;
    qint64 span = 0; // the header, the data and the pad byte
    QByteArray id;
    bool info = false;
};

struct Walk {
    bool ok = false; // false: the file is not a RIFF WAVE that could be read
    bool clean = false; // the chunks run to the end of the file (less than a header's room left)
    qint64 riffSize = 0;
    qint64 endOfChunks = 12;
    QList<Chunk> chunks;
    QString problem;
};

Walk walkRiff(int fd, qint64 size)
{
    Walk walk;
    QByteArray head;
    if (!readBytes(fd, size, 0, 12, &head) || head.left(4) != "RIFF" || head.mid(8, 4) != "WAVE") {
        walk.problem = QStringLiteral("it is not a RIFF WAVE file");
        return walk;
    }
    walk.riffSize = qint64(qFromLittleEndian<quint32>(head.constData() + 4));
    walk.ok = true;
    qint64 at = 12;
    while (size - at >= 8) {
        QByteArray header;
        if (!readBytes(fd, size, at, 8, &header)) {
            walk.ok = false;
            walk.problem = QStringLiteral("a chunk header could not be read");
            return walk;
        }
        const qint64 n = qint64(qFromLittleEndian<quint32>(header.constData() + 4));
        const qint64 span = 8 + n + (n & 1);
        if (span > size - at)
            return walk; // not clean: a chunk that runs past the end of the file
        Chunk chunk;
        chunk.at = at;
        chunk.span = span;
        chunk.id = header.left(4);
        if (chunk.id == "LIST" && n >= 4) {
            QByteArray kind;
            if (!readBytes(fd, size, at + 8, 4, &kind)) {
                walk.ok = false;
                walk.problem = QStringLiteral("a chunk could not be read");
                return walk;
            }
            chunk.info = kind == "INFO";
        }
        walk.chunks.append(chunk);
        at += span;
        walk.endOfChunks = at;
    }
    walk.clean = true;
    return walk;
}

// The first chunk after which nothing but the file's end is left, or the index of the first
// chunk that is not an INFO chunk and whose ID is `before` (compared in upper case).
// -1 when there is none.
qsizetype followerIndex(const Walk &walk, const QByteArray &before)
{
    for (qsizetype i = 0; i < walk.chunks.size(); ++i) {
        const Chunk &chunk = walk.chunks.at(i);
        if (!chunk.info && chunk.id.toUpper() == before.toUpper())
            return i;
    }
    return -1;
}

// Whether the chunk that followed an INFO chunk was an ID3 chunk (y12).
bool followerWasId3(const QByteArray &before)
{
    return before.toUpper() == "ID3 ";
}

// The position an INFO chunk goes to: before the chunk that followed it, or at the end. An ID3
// chunk that followed it and is gone (Remove all took it out) means the end of the chunks (y12).
// -1 when any other chunk that followed it is not there.
qint64 infoPlace(const Walk &walk, const QByteArray &before)
{
    if (before.isEmpty())
        return walk.endOfChunks;
    const qsizetype index = followerIndex(walk, before);
    if (index < 0)
        return followerWasId3(before) ? walk.endOfChunks : -1;
    return walk.chunks.at(index).at;
}

// Whether the walk's INFO chunks are exactly `kept`, once, where it goes (none when `kept` is
// empty). `walk` must be clean.
bool infoAsKept(
    int fd, qint64 size, const Walk &walk, const QByteArray &kept, const QByteArray &before)
{
    qsizetype infos = 0;
    qsizetype where = -1;
    for (qsizetype i = 0; i < walk.chunks.size(); ++i) {
        if (walk.chunks.at(i).info) {
            ++infos;
            if (where < 0)
                where = i;
        }
    }
    if (kept.isEmpty())
        return infos == 0;
    if (infos != 1)
        return false;
    const Chunk &chunk = walk.chunks.at(where);
    if (chunk.span != qint64(kept.size()))
        return false;
    QByteArray now;
    if (!readBytes(fd, size, chunk.at, chunk.span, &now) || now != kept)
        return false;
    // Where it goes: the chunk after it is the one that followed it, or it is the last.
    const qint64 after = chunk.at + chunk.span;
    if (before.isEmpty())
        return after == walk.endOfChunks;
    // y12: an ID3 chunk that followed it and is not in the file now: it is the last, as
    // infoPlace puts it.
    if (followerWasId3(before) && followerIndex(walk, before) < 0)
        return after == walk.endOfChunks;
    return where + 1 < walk.chunks.size() && !walk.chunks.at(where + 1).info
        && walk.chunks.at(where + 1).id.toUpper() == before.toUpper();
}

// Whether any of the walk's chunks is an INFO chunk.
bool hasInfo(const Walk &walk)
{
    for (const Chunk &chunk : walk.chunks) {
        if (chunk.info)
            return true;
    }
    return false;
}

// Whether the tag library walks the file's chunks as `walk` does. It stops at the first chunk
// whose ID is not four characters from 32 to 127 (and reads an odd chunk's non-zero pad byte as
// the next chunk's start when such an ID follows it), and saves a new chunk right after the last
// chunk it read; so the copy it saves would not walk clean, or an ID3 chunk it never read would go
// at Undo. It reads an ID3v2 tag only from a chunk named `ID3 ` or `id3 `.
bool walkedAsTheTagLibraryDoes(const Walk &walk)
{
    for (const Chunk &chunk : walk.chunks) {
        for (const char c : chunk.id) {
            const auto b = quint8(c);
            if (b < 32 || b > 127)
                return false;
        }
        if (chunk.id.toUpper() == "ID3 " && chunk.id != "ID3 " && chunk.id != "id3 ")
            return false;
    }
    return true;
}

}

// ---- the public part ------------------------------------------------------------------------

KeptWhole keepApeTag(const QString &path)
{
    KeptWhole kept;
    const Open file(path, false);
    if (!file.ok()) {
        kept.problem = QStringLiteral("the file could not be opened");
        return kept;
    }
    const ApeSpot spot = findApe(file.fd, file.size);
    if (!spot.ok) {
        kept.problem
            = spot.problem.isEmpty() ? QStringLiteral("the file could not be read") : spot.problem;
        return kept;
    }
    if (!readBytes(file.fd, file.size, spot.start, spot.end - spot.start, &kept.bytes)) {
        kept.problem = QStringLiteral("the tag could not be read");
        return kept;
    }
    kept.ok = true;
    return kept;
}

KeptWhole keepInfoChunk(const QString &path)
{
    KeptWhole kept;
    const Open file(path, false);
    if (!file.ok()) {
        kept.problem = QStringLiteral("the file could not be opened");
        return kept;
    }
    const Walk walk = walkRiff(file.fd, file.size);
    if (!walk.ok) {
        kept.problem = walk.problem;
        return kept;
    }
    if (!walk.clean) {
        // The chunk that runs past the end: a LIST chunk there may be an INFO chunk the tag
        // library reads and rewrites, so it cannot be kept as "none".
        QByteArray head;
        if (readBytes(file.fd, file.size, walk.endOfChunks, 4, &head) && head == "LIST") {
            kept.problem = QStringLiteral("a LIST chunk runs past the end of the file");
            return kept;
        }
    }
    // x09, x10: a file with an INFO chunk whose chunks do not run to its end (a truncated data
    // chunk, an odd last chunk with no pad byte) is a doubt at the first write: the put-back
    // works on the copy the tag library saved, and would refuse such a copy after the change was
    // made. The same file with no INFO chunk is saved as before.
    if (!walk.clean && hasInfo(walk)) {
        kept.problem = QStringLiteral("the chunks of the file do not run to its end");
        return kept;
    }
    // x13: Undo keeps one INFO chunk, so a file with two would lose the second at every Undo. That
    // is a doubt, and a doubt is a refusal at the first write.
    qsizetype infoChunks = 0;
    for (const Chunk &chunk : walk.chunks)
        infoChunks += chunk.info ? 1 : 0;
    if (infoChunks > 1) {
        kept.problem = QStringLiteral("the file has more than one INFO chunk");
        return kept;
    }
    // A WAV with an INFO chunk whose chunks the tag library does not read as they are is a doubt
    // at the first write: the put-back works on the copy that library saved.
    if (infoChunks > 0 && !walkedAsTheTagLibraryDoes(walk)) {
        kept.problem = QStringLiteral("a chunk of the file is not one the tag library reads");
        return kept;
    }
    for (qsizetype i = 0; i < walk.chunks.size(); ++i) {
        const Chunk &chunk = walk.chunks.at(i);
        if (!chunk.info)
            continue;
        if (chunk.span > kMostKept
            || !readBytes(file.fd, file.size, chunk.at, chunk.span, &kept.bytes)) {
            kept.bytes.clear();
            kept.problem = QStringLiteral("the chunk could not be read");
            return kept;
        }
        // The chunk that followed it, not counting a second INFO chunk.
        qsizetype next = i + 1;
        while (next < walk.chunks.size() && walk.chunks.at(next).info)
            ++next;
        // A file whose chunks do not run to its end, with an INFO chunk, was refused above, so a
        // follower is never read "where it stands" past the end.
        if (next < walk.chunks.size())
            kept.before = walk.chunks.at(next).id;
        break;
    }
    kept.ok = true;
    return kept;
}

bool apeTagIs(const QString &path, const QByteArray &kept)
{
    const KeptWhole now = keepApeTag(path);
    return now.ok && now.bytes == kept;
}

bool infoChunkIs(const QString &path, const QByteArray &kept, const QByteArray &before)
{
    const Open file(path, false);
    if (!file.ok())
        return false;
    const Walk walk = walkRiff(file.fd, file.size);
    if (!walk.ok)
        return false;
    // None wanted and none to be seen is as wanted, whatever follows the chunks that were read.
    if (kept.isEmpty() && !hasInfo(walk))
        return true;
    // Otherwise a file whose chunks do not run to its end is in doubt.
    if (!walk.clean)
        return false;
    return infoAsKept(file.fd, file.size, walk, kept, before);
}

QString putApeTag(const QString &copy, const QByteArray &kept)
{
    if (qint64(kept.size()) > kMostKept)
        return QStringLiteral("the kept APEv2 tag is too large to give back");
    Open file(copy, true);
    if (!file.ok())
        return QStringLiteral("the copy could not be opened for the APEv2 tag");
    const ApeSpot spot = findApe(file.fd, file.size);
    if (!spot.ok) {
        return QStringLiteral("the APEv2 tag could not be found in the copy: ")
            + (spot.problem.isEmpty() ? QStringLiteral("it could not be read") : spot.problem);
    }
    QByteArray now;
    if (!readBytes(file.fd, file.size, spot.start, spot.end - spot.start, &now))
        return QStringLiteral("the copy's APEv2 tag could not be read");
    if (now == kept)
        return QString();
    if (!splice(file.fd, file.size, spot.start, spot.end - spot.start, kept))
        return QStringLiteral("the APEv2 tag could not be written into the copy");
    // What was written is read again, from the footer, before the copy is trusted.
    struct stat info { };
    if (::fstat(file.fd, &info) != 0)
        return QStringLiteral("the copy could not be looked at after the APEv2 tag");
    const qint64 size = qint64(info.st_size);
    const ApeSpot after = findApe(file.fd, size);
    QByteArray check;
    if (!after.ok || !readBytes(file.fd, size, after.start, after.end - after.start, &check)
        || check != kept) {
        return QStringLiteral("the APEv2 tag in the copy is not the kept one");
    }
    return QString();
}

QString putInfoChunk(const QString &copy, const QByteArray &kept, const QByteArray &before)
{
    if (qint64(kept.size()) > kMostKept)
        return QStringLiteral("the kept INFO chunk is too large to give back");
    if ((kept.size() & 1) != 0)
        return QStringLiteral("the kept INFO chunk has no pad byte");
    Open file(copy, true);
    if (!file.ok())
        return QStringLiteral("the copy could not be opened for the INFO chunk");
    qint64 size = file.size;
    Walk walk = walkRiff(file.fd, size);
    if (!walk.ok)
        return QStringLiteral("the INFO chunk could not be given back: ") + walk.problem;
    if (kept.isEmpty() && !hasInfo(walk))
        return QString(); // none wanted, none to be seen
    if (!walk.clean)
        return QStringLiteral(
            "the INFO chunk could not be given back: a chunk of the copy runs past its end");
    if (infoAsKept(file.fd, size, walk, kept, before))
        return QString(); // as kept already: nothing to write, whatever the RIFF size says
    // The RIFF size is not asked here either: the tag library's save leaves a copy whose RIFF size
    // does not count bytes after its last chunk, and refusing here would leave the change made and
    // its Undo failed. The RIFF size is written below and read back.

    // The INFO chunks the copy holds go, last first; the kept one then goes before the chunk that
    // followed it. Each step starts from what the file is now.
    bool changed = false;
    for (qsizetype i = walk.chunks.size() - 1; i >= 0; --i) {
        const Chunk chunk = walk.chunks.at(i);
        if (!chunk.info)
            continue;
        if (!splice(file.fd, size, chunk.at, chunk.span, QByteArray()))
            return QStringLiteral("the INFO chunk could not be taken out of the copy");
        size -= chunk.span;
        changed = true;
    }
    if (changed) {
        walk = walkRiff(file.fd, size);
        if (!walk.ok || !walk.clean)
            return QStringLiteral("the copy could not be read after the INFO chunk was taken out");
    }
    if (!kept.isEmpty()) {
        const qint64 place = infoPlace(walk, before);
        if (place < 0)
            return QStringLiteral("the chunk the INFO chunk came before is not in the copy");
        if (!splice(file.fd, size, place, 0, kept))
            return QStringLiteral("the INFO chunk could not be written into the copy");
        size += qint64(kept.size());
    }
    if (size - 8 > qint64(0xFFFFFFFFu))
        return QStringLiteral("the copy is too large for its RIFF size");
    QByteArray field(4, '\0');
    qToLittleEndian<quint32>(quint32(size - 8), field.data());
    if (!writeAt(file.fd, field.constData(), 4, 4))
        return QStringLiteral("the RIFF size could not be written into the copy");

    // What was written is read again before the copy is trusted.
    struct stat info { };
    if (::fstat(file.fd, &info) != 0 || qint64(info.st_size) != size)
        return QStringLiteral("the copy is not the size the INFO chunk made it");
    const Walk after = walkRiff(file.fd, size);
    if (!after.ok || !after.clean || after.riffSize != size - 8
        || !infoAsKept(file.fd, size, after, kept, before)) {
        return QStringLiteral("the INFO chunk in the copy is not the kept one");
    }
    return QString();
}

// ---- round 3: the pictures stay; what cannot be read is counted ---------------------------------

std::optional<QByteArray> apePicturesOnly(const QByteArray &tag)
{
    if (tag.isEmpty())
        return QByteArray();
    QList<ApeItem> items;
    if (!apeItemsOf(tag, &items))
        return std::nullopt;
    QByteArray body;
    quint32 pictures = 0;
    for (const ApeItem &item : std::as_const(items)) {
        if (!isApePicture(item))
            continue;
        body += tag.mid(qsizetype(item.at), qsizetype(item.span));
        ++pictures;
    }
    if (pictures == 0)
        return QByteArray();
    // LOCK-WHOLE: a tag of pictures only is kept as it is, in whatever form it has.
    if (qsizetype(pictures) == items.size())
        return tag;
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(pictures) + le32(flags)
            + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

bool apeTagStandsBehindTheLast(const QString &path)
{
    const Open file(path, false);
    if (!file.ok())
        return true;
    const ApeSpot last = findApe(file.fd, file.size);
    if (!last.ok)
        return true;
    if (last.start == last.end)
        return false;
    const ApeSpot before = findApeEndingAt(file.fd, file.size, last.start);
    return !before.ok || before.start != before.end;
}

int apeItemsUnread(const QString &path)
{
    const KeptWhole kept = keepApeTag(path);
    // A tag the keep cannot place is not taken out whole (W-WHOLE-OUT round 4), so it counts no
    // item as unread (R-HIDDEN).
    if (!kept.ok)
        return 0;
    return apeItemsUnreadOf(kept.bytes);
}

namespace {

// An INFO item the reader shows: its ID is one the tag library reads (asked of it, with a text of
// its own, not judged from a list) and its value is UTF-8.
bool infoItemIsRead(const QByteArray &id, const QByteArray &value)
{
    TagLib::RIFF::Info::Tag probe;
    probe.setFieldText(TagLib::ByteVector(id.constData(), 4), TagLib::String("x"));
    if (probe.properties().size() == 0)
        return false;
    QByteArray text = value;
    while (text.endsWith('\0'))
        text.chop(1);
    return QByteArrayView(text).isValidUtf8();
}

}

int infoItemsUnread(const QString &path)
{
    const Open file(path, false);
    if (!file.ok())
        return 0;
    const Walk walk = walkRiff(file.fd, file.size);
    if (!walk.ok)
        return 0;
    int unread = 0;
    bool first = true;
    for (const Chunk &chunk : walk.chunks) {
        if (!chunk.info)
            continue;
        const bool read = first; // only the first INFO chunk is read
        first = false;
        QByteArray bytes;
        if (chunk.span > kMostKept
            || !readBytes(file.fd, file.size, chunk.at, chunk.span, &bytes)) {
            ++unread;
            continue;
        }
        const qint64 end = qMin<qint64>(
            8 + qint64(qFromLittleEndian<quint32>(bytes.constData() + 4)), qint64(bytes.size()));
        qint64 at = 12;
        while (at < end) {
            if (end - at < 8) {
                ++unread;
                break;
            }
            const qint64 length = qint64(qFromLittleEndian<quint32>(bytes.constData() + at + 4));
            if (length > end - at - 8) {
                ++unread;
                break;
            }
            const QByteArray id = bytes.mid(qsizetype(at), 4);
            const QByteArray value = bytes.mid(qsizetype(at + 8), qsizetype(length));
            at += 8 + length + (length & 1);
            if (!read || !infoItemIsRead(id, value))
                ++unread;
        }
    }
    return unread;
}

// ---- no ID3v2 tag where there was none (w02) -------------------------------------------------

namespace {

// The size of the ID3v2 tag that starts at the beginning of the file, header and footer included;
// 0 when the file does not start with one; -1 when its header is a doubt.
qint64 id3v2AtStart(int fd, qint64 size)
{
    QByteArray head;
    if (size < 3 || !readBytes(fd, size, 0, 3, &head) || head != "ID3")
        return 0;
    if (!readBytes(fd, size, 0, 10, &head))
        return -1;
    qint64 body = 0;
    for (int i = 6; i < 10; ++i) {
        const quint8 b = quint8(head.at(i));
        if ((b & 0x80) != 0)
            return -1;
        body = (body << 7) | b;
    }
    const qint64 total = 10 + body + ((quint8(head.at(5)) & 0x10) != 0 ? 10 : 0);
    return total > size ? -1 : total;
}

bool isWave(int fd, qint64 size)
{
    QByteArray head;
    return readBytes(fd, size, 0, 12, &head) && head.left(4) == "RIFF" && head.mid(8, 4) == "WAVE";
}

// The tag library reads an ID3v2 tag from a chunk named exactly `ID3 ` or `id3 `, and from none
// other (a chunk named `Id3 ` is a chunk like any other to it).
bool isId3Chunk(const Chunk &chunk)
{
    return chunk.id == "ID3 " || chunk.id == "id3 ";
}

}

bool id3v2MayBeIn(const QString &path)
{
    const Open file(path, false);
    if (!file.ok())
        return true;
    if (!isWave(file.fd, file.size))
        return id3v2AtStart(file.fd, file.size) != 0;
    const Walk walk = walkRiff(file.fd, file.size);
    if (!walk.ok || !walk.clean)
        return true;
    return std::any_of(walk.chunks.cbegin(), walk.chunks.cend(), isId3Chunk);
}

bool id3v2StandsBehindTheFirst(const QString &path)
{
    const Open file(path, false);
    if (!file.ok())
        return true;
    if (!isWave(file.fd, file.size)) {
        const qint64 total = id3v2AtStart(file.fd, file.size);
        if (total < 0)
            return true;
        if (total == 0)
            return false;
        QByteArray head;
        return readBytes(file.fd, file.size, total, 3, &head) && head == "ID3";
    }
    const Walk walk = walkRiff(file.fd, file.size);
    if (!walk.ok || !walk.clean)
        return true;
    bool seenFirst = false;
    for (const Chunk &chunk : walk.chunks) {
        if (!isId3Chunk(chunk))
            continue;
        if (!seenFirst) {
            seenFirst = true;
            continue;
        }
        QByteArray head;
        if (readBytes(file.fd, file.size, chunk.at + 8, 3, &head) && head == "ID3")
            return true;
    }
    return false;
}

QString takeOutId3v2(const QString &copy)
{
    Open file(copy, true);
    if (!file.ok())
        return QStringLiteral("the copy could not be opened to take out the ID3v2 tag");
    qint64 size = file.size;
    if (!isWave(file.fd, size)) {
        // An MP3: the tag at the start goes, the bytes after it move up.
        for (int round = 0; round < 8; ++round) {
            const qint64 total = id3v2AtStart(file.fd, size);
            if (total < 0)
                return QStringLiteral("the ID3v2 tag in the copy could not be measured");
            if (total == 0)
                break;
            if (!splice(file.fd, size, 0, total, QByteArray()))
                return QStringLiteral("the ID3v2 tag could not be taken out of the copy");
            size -= total;
        }
        if (id3v2AtStart(file.fd, size) != 0)
            return QStringLiteral("an ID3v2 tag is still in the copy");
        return QString();
    }

    // A WAV: every ID3 chunk goes, last first, and the RIFF size is set.
    Walk walk = walkRiff(file.fd, size);
    if (!walk.ok || !walk.clean)
        return QStringLiteral(
            "the ID3 chunk could not be taken out: a chunk of the copy runs past its end");
    // The RIFF size is not asked here: a copy whose RIFF size counts bytes after its last chunk
    // (the tag library's save does not keep them counted) gets the file's size below, as
    // putInfoChunk gives it. Refusing here would leave the change made and its Undo failed.
    bool changed = false;
    for (qsizetype i = walk.chunks.size() - 1; i >= 0; --i) {
        const Chunk chunk = walk.chunks.at(i);
        if (!isId3Chunk(chunk))
            continue;
        if (!splice(file.fd, size, chunk.at, chunk.span, QByteArray()))
            return QStringLiteral("the ID3 chunk could not be taken out of the copy");
        size -= chunk.span;
        changed = true;
    }
    if (!changed)
        return QString();
    QByteArray field(4, '\0');
    qToLittleEndian<quint32>(quint32(size - 8), field.data());
    if (!writeAt(file.fd, field.constData(), 4, 4))
        return QStringLiteral("the RIFF size could not be written into the copy");
    struct stat info { };
    if (::fstat(file.fd, &info) != 0 || qint64(info.st_size) != size)
        return QStringLiteral("the copy is not the size the ID3 chunk's removal made it");
    const Walk after = walkRiff(file.fd, size);
    if (!after.ok || !after.clean || after.riffSize != size - 8
        || std::any_of(after.chunks.cbegin(), after.chunks.cend(), isId3Chunk)) {
        return QStringLiteral("an ID3 chunk is still in the copy");
    }
    return QString();
}

// ---- what outside the tags is not given back (round 5) --------------------------------------

namespace {

// A read-only stream, held before the WAV file that uses it is made.
struct ReadOnlyStream {
    TagLib::FileStream stream;
    explicit ReadOnlyStream(const char *name)
        : stream(name, true)
    {
    }
};

// A WAV as the tag library walks it. The chunk accessors are protected, so this opens them; no
// audio properties are read, and the file is opened for reading only.
class LibraryWalk : private ReadOnlyStream, public TagLib::RIFF::WAV::File {
public:
    explicit LibraryWalk(const QByteArray &name)
        : ReadOnlyStream(name.constData())
        , TagLib::RIFF::WAV::File(&stream, false)
    {
    }
    using TagLib::RIFF::File::chunkCount;
    using TagLib::RIFF::File::chunkName;
    using TagLib::RIFF::File::chunkOffset;
};

// The offsets of the data of the chunks the tag library reads an ID3v2 tag from: those of its own
// chunk list (it stops at a chunk ID with a byte outside 32-127) named `ID3 ` or `id3 `. False when
// the file could not be opened by it.
bool libraryId3Data(const QString &path, QSet<qint64> *offsets)
{
    const QByteArray name = QFile::encodeName(path);
    LibraryWalk file(name);
    if (!file.isValid())
        return false;
    for (unsigned int i = 0; i < file.chunkCount(); ++i) {
        const TagLib::ByteVector id = file.chunkName(i);
        if (id == "ID3 " || id == "id3 ")
            offsets->insert(qint64(file.chunkOffset(i)));
    }
    return true;
}

// Whether `count` bytes at `atA` of one file are the `count` bytes at `atB` of the other, read in
// blocks.
bool sameBytes(int fdA, qint64 atA, int fdB, qint64 atB, qint64 count)
{
    QByteArray x;
    QByteArray y;
    for (qint64 done = 0; done < count;) {
        const qint64 n = std::min(kBlock, count - done);
        x.resize(qsizetype(n));
        y.resize(qsizetype(n));
        if (!readAt(fdA, x.data(), n, atA + done) || !readAt(fdB, y.data(), n, atB + done)
            || x != y)
            return false;
        done += n;
    }
    return true;
}

// The chunks of a WAV that are neither its INFO chunk nor an ID3 chunk the tag library reads.
QList<Chunk> chunksOutsideTheTags(const Walk &walk, const QSet<qint64> &readAsId3)
{
    QList<Chunk> outside;
    for (const Chunk &chunk : walk.chunks) {
        if (chunk.info || readAsId3.contains(chunk.at + 8))
            continue;
        outside.append(chunk);
    }
    return outside;
}

QString lostFromWav(const Open &a, const Open &b, const QString &before, const QString &after,
    const QByteArray &kept)
{
    const Walk walkA = walkRiff(a.fd, a.size);
    const Walk walkB = walkRiff(b.fd, b.size);
    if (!walkA.ok || !walkA.clean)
        return QStringLiteral("the chunks of the file before do not run to its end");
    if (!walkB.ok || !walkB.clean)
        return QStringLiteral("the chunks of the file after do not run to its end");
    QSet<qint64> id3A;
    QSet<qint64> id3B;
    if (!libraryId3Data(before, &id3A) || !libraryId3Data(after, &id3B))
        return QStringLiteral("the tag library could not list the chunks of the file");
    const QList<Chunk> outsideA = chunksOutsideTheTags(walkA, id3A);
    const QList<Chunk> outsideB = chunksOutsideTheTags(walkB, id3B);
    if (outsideA.size() != outsideB.size()) {
        return QStringLiteral("%1 chunks outside the tags were there and %2 are left")
            .arg(outsideA.size())
            .arg(outsideB.size());
    }
    // Round 6: as a set. The tag library takes `bext` and `iXML` out at every save and puts them
    // back at the end, so a chunk is matched wherever it stands: each chunk of the file before
    // takes one unmatched chunk of the file after with the same ID, span and bytes.
    // LOCK-WHOLE: only `bext` and `iXML` may move. The place in the file after of each matched
    // chunk with another ID may not be lower than that of the one matched before it.
    QList<bool> taken(outsideB.size(), false);
    qsizetype lastPlace = -1;
    for (qsizetype i = 0; i < outsideA.size(); ++i) {
        const Chunk &x = outsideA.at(i);
        bool found = false;
        for (qsizetype j = 0; j < outsideB.size() && !found; ++j) {
            const Chunk &y = outsideB.at(j);
            if (taken.at(j) || x.id != y.id || x.span != y.span
                || !sameBytes(a.fd, x.at, b.fd, y.at, x.span))
                continue;
            taken[j] = true;
            found = true;
            if (x.id != "bext" && x.id != "iXML") {
                if (j < lastPlace)
                    return QStringLiteral("the chunks outside the tags are not in their order");
                lastPlace = j;
            }
        }
        if (!found) {
            return QStringLiteral("the chunk %1 (number %2 outside the tags) is not as it was")
                .arg(QString::fromLatin1(x.id.toPercentEncoding()))
                .arg(i + 1);
        }
    }
    if (kept.isEmpty())
        return QString();
    qsizetype infos = 0;
    QByteArray now;
    for (const Chunk &chunk : walkB.chunks) {
        if (!chunk.info)
            continue;
        ++infos;
        if (chunk.span != qint64(kept.size())
            || !readBytes(b.fd, b.size, chunk.at, chunk.span, &now))
            now.clear();
    }
    if (infos != 1 || now != kept)
        return QStringLiteral("the INFO chunk is not the kept one");
    return QString();
}

QString lostFromMp3(const Open &a, const Open &b, const QByteArray &kept)
{
    const qint64 startA = id3v2AtStart(a.fd, a.size);
    const qint64 startB = id3v2AtStart(b.fd, b.size);
    if (startA < 0 || startB < 0)
        return QStringLiteral("the ID3v2 tag at the start of a file could not be measured");
    const ApeSpot apeA = findApe(a.fd, a.size);
    const ApeSpot apeB = findApe(b.fd, b.size);
    if (!apeA.ok || !apeB.ok)
        return QStringLiteral("the end of a file could not be read for its tags");
    if (startA > apeA.start || startB > apeB.start)
        return QStringLiteral("a tag at the end of a file reaches into the tag at its start");
    const qint64 lengthA = apeA.start - startA;
    const qint64 lengthB = apeB.start - startB;
    if (lengthA != lengthB)
        return QStringLiteral("the bytes between the tags are %1 and were %2")
            .arg(lengthB)
            .arg(lengthA);
    if (!sameBytes(a.fd, startA, b.fd, startB, lengthA))
        return QStringLiteral("the bytes between the tags are not as they were");
    if (kept.isEmpty())
        return QString();
    QByteArray now;
    if (!readBytes(b.fd, b.size, apeB.start, apeB.end - apeB.start, &now) || now != kept)
        return QStringLiteral("the APEv2 tag is not the kept one");
    return QString();
}

}

QString lostOutsideTheTags(const QString &before, const QString &after, const QByteArray &kept)
{
    const Open a(before, false);
    const Open b(after, false);
    if (!a.ok() || !b.ok())
        return QStringLiteral("a file could not be opened");
    const bool waveA = isWave(a.fd, a.size);
    if (waveA != isWave(b.fd, b.size))
        return QStringLiteral("the file is not the kind of file it was");
    return waveA ? lostFromWav(a, b, before, after, kept) : lostFromMp3(a, b, kept);
}

int apeItemsUnreadOf(const QByteArray &tag, qint64 *keyLooks)
{
    if (tag.isEmpty())
        return 0;
    QList<ApeItem> items;
    if (!apeItemsOf(tag, &items))
        return 1;
    // LOCK-WHOLE: the tag library reads at most 50,000 items (MAX_APE_ITEM_COUNT); each item
    // past them is unread. Of the others, walked from the last back to the first with the
    // upper-case keys seen so far (one pass, linear), a text item whose key a later item
    // has is unread: the library keeps the later one.
    constexpr qsizetype maxItems = 50000;
    int unread = 0;
    qint64 looks = 0;
    if (items.size() > maxItems)
        unread += int(items.size() - maxItems);
    QSet<QByteArray> seen;
    for (qsizetype i = std::min(items.size(), maxItems) - 1; i >= 0; --i) {
        const ApeItem &item = items.at(i);
        // `insert` on a set gives no answer of its own, so ask first.
        const QByteArray upper = item.key.toUpper();
        const bool later = seen.contains(upper);
        ++looks;
        seen.insert(upper);
        // An item unread before LOCK-WHOLE stays unread when a later key is equal (review).
        if ((later && item.type == 0) || (!isApePicture(item) && !isApeReadText(item)))
            ++unread;
    }
    if (keyLooks)
        *keyLooks = looks;
    return unread;
}

}
