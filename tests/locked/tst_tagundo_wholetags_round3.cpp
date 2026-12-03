// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 3: a WAV whose RIFF size counts bytes past its last
// chunk is undone whole (y06); an ID3v2 tag that holds no frame counts as none (y03, y04, y05,
// y10); an INFO chunk whose follower was an ID3 chunk now gone goes at the end (y12);
// takeOutId3v2's own paths). Written by the planner, not the builder. The builder makes these pass
// by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG). The review of round 2
// (logs/review-fix-un-whole-tag-round2-review.md; fixtures in logs/review-uw2/). The first rows are
// the reviewer's proposed test, taken as it was written. Each row works on a fixture made here byte
// by byte.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <taglib/commentsframe.h>
#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/textidentificationframe.h>
#include <taglib/wavfile.h>

#include <memory>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tags/wholetags.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// ---- APEv2, by the format (apev2 2.000: a header, the items, a footer) ----

QByteArray apeTag(const QList<QPair<QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &item : items)
        body += le32(quint32(item.second.size())) + le32(0) + item.first + '\0' + item.second;
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(quint32(items.size()))
            + le32(flags) + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

// [start, end) of the APEv2 tag before an ID3v1 tag at the end; start == end for none.
QPair<qsizetype, qsizetype> apeRegion(const QByteArray &bytes)
{
    qsizetype end = bytes.size();
    if (end >= 128 && bytes.mid(end - 128, 3) == "TAG")
        end -= 128;
    if (end < 32 || bytes.mid(end - 32, 8) != "APETAGEX")
        return { end, end };
    const quint32 size = qFromLittleEndian<quint32>(bytes.constData() + end - 20);
    const quint32 flags = qFromLittleEndian<quint32>(bytes.constData() + end - 12);
    return { end - qsizetype(size) - ((flags & 0x80000000u) ? 32 : 0), end };
}

QByteArray apeOf(const QString &path)
{
    const QByteArray bytes = bytesOf(path);
    const auto region = apeRegion(bytes);
    return bytes.mid(region.first, region.second - region.first);
}

// ---- RIFF, by the format ----

struct Chunk {
    QByteArray id;
    QByteArray bytes; // with its header and pad byte
};

QList<Chunk> chunks(const QByteArray &bytes)
{
    QList<Chunk> out;
    if (bytes.left(4) != "RIFF" || bytes.mid(8, 4) != "WAVE")
        return out;
    qsizetype at = 12;
    while (at + 8 <= bytes.size()) {
        const quint32 n = qFromLittleEndian<quint32>(bytes.constData() + at + 4);
        const qsizetype next = qMin(bytes.size(), at + 8 + qsizetype(n) + qsizetype(n & 1u));
        out.append({ bytes.mid(at, 4) == "LIST" ? QByteArray("LIST/") + bytes.mid(at + 8, 4)
                                                : bytes.mid(at, 4),
            bytes.mid(at, next - at) });
        at = next;
    }
    return out;
}

QByteArray infoOf(const QString &path)
{
    for (const Chunk &chunk : chunks(bytesOf(path))) {
        if (chunk.id == "LIST/INFO")
            return chunk.bytes;
    }
    return QByteArray();
}

// ---- ID3v2, read through the tag library ----

// basic.mp3 or basic.wav saved by the tag library with only these ID3v2 frames (none: no ID3v2
// tag at all), and no other tag.
bool id3Only(const QString &path, const QList<TagLib::ID3v2::Frame *> &frames)
{
    const QByteArray name = QFile::encodeName(path);
    const bool wave = path.endsWith(QLatin1String(".wav"));
    std::unique_ptr<TagLib::File> file;
    TagLib::ID3v2::Tag *tag = nullptr;
    if (wave) {
        auto *wav = new TagLib::RIFF::WAV::File(name.constData(), false);
        file.reset(wav);
        tag = wav->ID3v2Tag();
    } else {
        auto *mpeg = new TagLib::MPEG::File(name.constData(), false);
        file.reset(mpeg);
        tag = mpeg->ID3v2Tag(true);
    }
    std::vector<TagLib::ID3v2::Frame *> all; // collected first: removing changes the tag's list
    for (TagLib::ID3v2::Frame *frame : tag->frameList())
        all.push_back(frame);
    for (TagLib::ID3v2::Frame *frame : all)
        tag->removeFrame(frame);
    for (TagLib::ID3v2::Frame *frame : frames)
        tag->addFrame(frame);
    if (wave) {
        return static_cast<TagLib::RIFF::WAV::File *>(file.get())
            ->save(TagLib::RIFF::WAV::File::ID3v2, TagLib::File::StripOthers, TagLib::ID3v2::v4);
    }
    auto *mpeg = static_cast<TagLib::MPEG::File *>(file.get());
    if (frames.isEmpty())
        return mpeg->strip(TagLib::MPEG::File::AllTags) && mpeg->save();
    return mpeg->save(TagLib::MPEG::File::ID3v2, TagLib::File::StripOthers, TagLib::ID3v2::v4);
}

// Items in an order the tag library does not keep (it sorts them when it saves).
const QList<QPair<QByteArray, QByteArray>> kApeItems
    = { { "Title", "ape title" }, { "Artist", "ape artist" }, { "Album", "ape album" } };

QByteArray riffOf(const QByteArray &body)
{
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

// basic.wav's chunks (fmt, data, id3), each with its header and pad byte.
QList<QByteArray> wavParts()
{
    QList<QByteArray> out;
    for (const Chunk &chunk : chunks(bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.wav"))))
        out << chunk.bytes;
    return out;
}

QByteArray infoWith(const QList<QPair<QByteArray, QByteArray>> &items)
{
    QByteArray body = "INFO";
    for (const auto &item : items) {
        QByteArray value = item.second + '\0';
        body += item.first + le32(quint32(value.size())) + value;
        if (value.size() & 1)
            body += '\0';
    }
    return QByteArray("LIST") + le32(quint32(body.size())) + body;
}


QByteArray chunk(const QByteArray &id, const QByteArray &content)
{
    QByteArray out = id + le32(quint32(content.size())) + content;
    if (content.size() & 1)
        out += '\0';
    return out;
}

QByteArray kInfo()
{
    return infoWith({ { "INAM", "info title" }, { "IART", "info artist!" } });
}

TagChanges changeOf(const QString &how, const QString &path)
{
    TagChanges change;
    if (how == QLatin1String("title")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    } else if (how == QLatin1String("six")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
        change.fields.insert(QStringLiteral("Artist"), { QStringLiteral("a new artist") });
        change.fields.insert(QStringLiteral("Comment"), { QStringLiteral("a comment") });
        change.fields.insert(QStringLiteral("Rating"), { QStringLiteral("2.5") });
    } else if (how == QLatin1String("rating")) {
        change.fields.insert(QStringLiteral("Rating"), QStringList());
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    }
    return change;
}

bool hasId3Chunk(const QByteArray &bytes)
{
    for (const Chunk &one : chunks(bytes)) {
        if (one.bytes.left(4).toUpper() == "ID3 ")
            return true;
    }
    return false;
}

// An ID3v2.4 header with `body` bytes after it, the size synchsafe; `raw` (a body under 128):
// the last size byte has its top bit set, which a synchsafe size never has.
QByteArray id3Header(quint32 body, bool raw = false)
{
    QByteArray out = QByteArray("ID3") + char(4) + char(0) + char(0);
    for (int shift = 21; shift > 0; shift -= 7)
        out += char((body >> shift) & 0x7f);
    out += raw ? char(quint8(body & 0x7f) | 0x80) : char(body & 0x7f);
    return out;
}

QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
}

}

class TagUndoWholeTagsRound3Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void aWavCountingBytesPastItsChunksIsUndoneWhole_data();
    void aWavCountingBytesPastItsChunksIsUndoneWhole();
    void anId3ChunkHoldingNoFrameCountsAsNone_data();
    void anId3ChunkHoldingNoFrameCountsAsNone();
    void anMp3WithAnEmptyId3v2TagAndApeShowsTheApeAfterUndo();
    void anInfoChunkBeforeAnId3ChunkRemoveAllTookOutComesBackAtTheEnd();
    void takeOutId3v2TakesEveryTagAtAnMp3sStart();
    void takeOutId3v2RefusesATagItCannotMeasure_data();
    void takeOutId3v2RefusesATagItCannotMeasure();
    void takeOutId3v2TakesAnId3ChunkSpeltInLowerCase();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagUndoWholeTagsRound3Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagUndoWholeTagsRound3Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagUndoWholeTagsRound3Test::aWavCountingBytesPastItsChunksIsUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "trailingNoId3", "plainNoId3" }) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound3Test::aWavCountingBytesPastItsChunksIsUndoneWhole()
{
    // y06, the reviewer's rows: INFO, no ID3 chunk, and (trailingNoId3) a RIFF size counting 3
    // bytes past the last chunk. Refused with the file as it was, or undone whole.
    QFETCH(QString, kind);
    QFETCH(QString, how);
    const QList<QByteArray> parts = wavParts();
    QCOMPARE(parts.size(), 3); // fmt, data, id3
    QByteArray body = parts.at(0) + kInfo() + parts.at(1);
    if (kind == QLatin1String("trailingNoId3"))
        body += QByteArray(3, '\0');
    const QByteArray fixture = riffOf(body);
    const QString path = place("y06.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY(!before.fields.isEmpty());

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("hostile"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    if (wrote.status != WriteResult::Status::Ok) {
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    QVERIFY2(undo.undo().failed.isEmpty(), "the change was made, and its Undo failed");
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
    const QByteArray now = bytesOf(path);
    QVERIFY2(now.contains("info title"), "the INFO chunk was taken out");
    QVERIFY2(!hasId3Chunk(now), "an ID3 chunk the file did not have is still there");
    QVERIFY2(now.contains(parts.at(1)), "the data chunk is not as it was");
}

void TagUndoWholeTagsRound3Test::anId3ChunkHoldingNoFrameCountsAsNone_data()
{
    // The reviewer's y03, y04, y05 and y10: an ID3 chunk the tag library reads as an ID3v2 tag
    // with no frame. The file shows what its INFO chunk holds, before and after Undo.
    QTest::addColumn<QString>("shape");
    QTest::addColumn<QString>("how");
    for (const char *shape : { "junk", "empty id3", "size-0 header", "junk first" }) {
        for (const char *how : { "title", "six" })
            QTest::newRow(QByteArray(shape).append(", ").append(how).constData())
                << QString::fromLatin1(shape) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound3Test::anId3ChunkHoldingNoFrameCountsAsNone()
{
    QFETCH(QString, shape);
    QFETCH(QString, how);
    const QList<QByteArray> parts = wavParts();
    QByteArray id3;
    if (shape == QLatin1String("empty id3"))
        id3 = chunk("id3 ", QByteArray());
    else if (shape == QLatin1String("size-0 header"))
        id3 = chunk("ID3 ", id3Header(0));
    else
        id3 = chunk("ID3 ", QByteArray("not a tag at all, junk"));
    const QByteArray body = shape == QLatin1String("junk first")
        ? id3 + parts.at(0) + kInfo() + parts.at(1)
        : parts.at(0) + kInfo() + parts.at(1) + id3;
    const QString path = place("y.wav");
    put(path, riffOf(body));
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("info title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, changeOf(how, path)).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
    QVERIFY2(bytesOf(path).contains(kInfo()), "the INFO chunk is not as it was");
}

void TagUndoWholeTagsRound3Test::anMp3WithAnEmptyId3v2TagAndApeShowsTheApeAfterUndo()
{
    // The same rule for an MP3: an ID3v2 tag of no frame (padding only) beside an APEv2 tag.
    const QString path = place("e.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    QVERIFY(id3Only(path, { }));
    put(path, id3Header(64) + QByteArray(64, '\0') + bytesOf(path) + apeTag(kApeItems));
    const QByteArray ape = apeOf(path);
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("ape title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Title edit"));
    QCOMPARE(int(undo.write(path, changeOf(QStringLiteral("title"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(tagsOf(path).fields, before.fields);
    QCOMPARE(apeOf(path), ape);
}

void TagUndoWholeTagsRound3Test::anInfoChunkBeforeAnId3ChunkRemoveAllTookOutComesBackAtTheEnd()
{
    // y12: fmt, INFO, a junk ID3 chunk, data, a junk id3 chunk. Remove all takes the ID3 chunks
    // out; Undo gives INFO back, at the end where its follower is gone, and fails on nothing.
    const QList<QByteArray> parts = wavParts();
    const QByteArray info = kInfo();
    const QByteArray fixture = riffOf(parts.at(0) + info + chunk("ID3 ", QByteArray("junk junk"))
        + parts.at(1) + chunk("id3 ", QByteArray("more junk!")));
    const QString path = place("y12.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(path, changeOf(QStringLiteral("remove"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(tagsOf(path).fields, before.fields);
    QCOMPARE(infoOf(path), info);
    const QByteArray after = bytesOf(path);
    QVERIFY(after.contains(parts.at(1)));
    QCOMPARE(qFromLittleEndian<quint32>(after.constData() + 4), quint32(after.size() - 8));
}

void TagUndoWholeTagsRound3Test::takeOutId3v2TakesEveryTagAtAnMp3sStart()
{
    // N2: two ID3v2 tags, one after the other, at the start of a copy: both go.
    const QString path = place("two.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    QVERIFY(id3Only(path, { }));
    const QByteArray audio = bytesOf(path);
    const QByteArray one = titleFrame("first");
    const QByteArray two = titleFrame("second");
    put(path, id3Header(quint32(one.size())) + one + id3Header(quint32(two.size())) + two + audio);
    QCOMPARE(tags::takeOutId3v2(path), QString());
    QCOMPARE(bytesOf(path), audio);
}

void TagUndoWholeTagsRound3Test::takeOutId3v2RefusesATagItCannotMeasure_data()
{
    QTest::addColumn<QString>("shape");
    QTest::newRow("a size past the end") << QStringLiteral("past");
    QTest::newRow("a size that is not synchsafe") << QStringLiteral("raw");
}

void TagUndoWholeTagsRound3Test::takeOutId3v2RefusesATagItCannotMeasure()
{
    // N3, N3b: a tag that cannot be measured is refused, with words; the copy is left as it was.
    // (A size past the end is refused twice over: splice() refuses it too.)
    QFETCH(QString, shape);
    const QString path = place("bad.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    QVERIFY(id3Only(path, { }));
    const QByteArray audio = bytesOf(path);
    const QByteArray frame = titleFrame("t");
    const QByteArray copy = shape == QLatin1String("past")
        ? id3Header(quint32(audio.size() + 4096)) + frame + audio
        : id3Header(quint32(frame.size()), true) + frame + audio;
    put(path, copy);
    QVERIFY(!tags::takeOutId3v2(path).isEmpty());
    QCOMPARE(bytesOf(path), copy);
}

void TagUndoWholeTagsRound3Test::takeOutId3v2TakesAnId3ChunkSpeltInLowerCase()
{
    // N6: a WAV's ID3 chunk is found in either case; every one goes, and the RIFF size is set.
    const QList<QByteArray> parts = wavParts();
    const QByteArray kept = riffOf(parts.at(0) + kInfo() + parts.at(1));
    const QString path = place("lower.wav");
    put(path, riffOf(parts.at(0) + kInfo() + chunk("id3 ", id3Header(0)) + parts.at(1)
        + chunk("ID3 ", id3Header(0))));
    QCOMPARE(tags::takeOutId3v2(path), QString());
    QCOMPARE(bytesOf(path), kept);
}

QTEST_MAIN(TagUndoWholeTagsRound3Test)
#include "tst_tagundo_wholetags_round3.moc"
