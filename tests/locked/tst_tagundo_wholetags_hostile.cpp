// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 2: a file whose APEv2 tag or INFO chunk is in doubt is
// refused at the first write, not found out at Undo; a file that had no ID3v2 tag has none after
// Undo; the pad byte and the APEv2 tag's place before an ID3v1 tag). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG). The review of UN-WHOLE-TAG round 1
// (logs/review-fix-un-whole-tag-review.md): three hostile shapes doubted only at Undo, so the change
// stayed or Undo took out a tag (the first rows are the reviewer's proposed test, taken as it was
// written: an APEv2 footer whose size claims the whole file, an INFO chunk running past the end, a
// RIFF size counting bytes past the last chunk); w02, a WAV with INFO and no ID3 chunk that no longer
// showed its fields after an edit and its Undo; x13, two INFO chunks, the second dropped by every
// Undo; M2 and M4, mutations no row caught. Each row works on a fixture made here byte by byte.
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

QByteArray id3v1(const QByteArray &title)
{
    QByteArray tag = QByteArray("TAG") + title.leftJustified(30, '\0', true);
    return tag.leftJustified(128, '\0', true);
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

void setApe(const QString &path, const QByteArray &ape)
{
    const QByteArray bytes = bytesOf(path);
    const auto region = apeRegion(bytes);
    put(path, bytes.left(region.first) + ape + bytes.mid(region.second));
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

QByteArray riff(const QList<Chunk> &parts)
{
    QByteArray body;
    for (const Chunk &chunk : parts)
        body += chunk.bytes;
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

QStringList chunkIds(const QString &path)
{
    QStringList ids;
    for (const Chunk &chunk : chunks(bytesOf(path)))
        ids << QString::fromLatin1(chunk.id).toUpper(); // the tag library writes "id3 " as "ID3 "
    return ids;
}

QByteArray infoOf(const QString &path)
{
    for (const Chunk &chunk : chunks(bytesOf(path))) {
        if (chunk.id == "LIST/INFO")
            return chunk.bytes;
    }
    return QByteArray();
}

void stripInfo(const QString &path)
{
    QList<Chunk> kept;
    for (const Chunk &chunk : chunks(bytesOf(path))) {
        if (chunk.id != "LIST/INFO")
            kept.append(chunk);
    }
    put(path, riff(kept));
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

TagLib::ID3v2::Frame *text(const char *id, const char *value)
{
    auto *frame = new TagLib::ID3v2::TextIdentificationFrame(id, TagLib::String::UTF8);
    frame->setText(TagLib::String(value, TagLib::String::UTF8));
    return frame;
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

TagChanges hostileChange(const QString &how, const QString &path)
{
    TagChanges change;
    if (how == QLatin1String("title")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    } else if (how == QLatin1String("rating")) {
        change.fields.insert(QStringLiteral("Rating"), QStringList());
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    }
    return change;
}

}

class TagUndoWholeTagsHostileTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void aWriteIsRefusedWholeOrUndoneWhole_data();
    void aWriteIsRefusedWholeOrUndoneWhole();
    void aWavWithTwoInfoChunksIsRefusedAtTheFirstWrite_data();
    void aWavWithTwoInfoChunksIsRefusedAtTheFirstWrite();
    void aWavWithInfoAndNoId3ChunkComesBackByteForByte_data();
    void aWavWithInfoAndNoId3ChunkComesBackByteForByte();
    void anMp3WithApeAndNoId3v2HasNoId3v2AfterUndo();
    void anInfoChunkOfOddSizeComesBackWithItsPadByte();
    void anApeTagComesBackBeforeTheId3v1Tag();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagUndoWholeTagsHostileTest::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagUndoWholeTagsHostileTest::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagUndoWholeTagsHostileTest::aWriteIsRefusedWholeOrUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "trailingBytes", "infoPastEnd", "apeOverId3v2" }) {
        for (const char *how : { "title", "remove", "rating" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsHostileTest::aWriteIsRefusedWholeOrUndoneWhole()
{
    // The reviewer's rows: a write the step keeps is refused before anything is written (the file
    // byte for byte as it was), or its Undo gives back what the reader showed and every INFO value
    // the file held. Never "the change is made, then the Undo fails".
    QFETCH(QString, kind);
    QFETCH(QString, how);
    QString path;
    QByteArray fixture;
    if (kind == QLatin1String("apeOverId3v2")) {
        QByteArray mp3 = bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"));
        if (mp3.size() >= 128 && mp3.mid(mp3.size() - 128, 3) == "TAG")
            mp3.chop(128);
        const QByteArray item = le32(9) + le32(0) + "Title" + '\0' + "ape title";
        const quint32 whole = quint32(mp3.size() + item.size() + 32); // footer only, the whole file
        fixture = mp3 + item + "APETAGEX" + le32(2000) + le32(whole) + le32(1) + le32(0)
            + QByteArray(8, '\0');
        path = place("h.mp3");
    } else {
        const QList<QByteArray> parts = wavParts();
        QCOMPARE(parts.size(), 3);
        const QByteArray info = infoWith({ { "INAM", "info title" }, { "IART", "info artist!" } });
        if (kind == QLatin1String("trailingBytes")) {
            fixture = riffOf(parts.at(0) + info + parts.at(1) + parts.at(2) + QByteArray(3, '\0'));
        } else {
            const QByteArray body = info.mid(8);
            fixture = riffOf(parts.at(0) + parts.at(1) + parts.at(2) + QByteArray("LIST")
                + le32(quint32(body.size() + 500)) + body);
        }
        path = place("w.wav");
    }
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY(!before.fields.isEmpty());

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("hostile"));
    const WriteResult wrote = undo.write(path, hostileChange(how, path));
    undo.end();
    if (wrote.status != WriteResult::Status::Ok) {
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    const TagUndo::Outcome back = undo.undo();
    QVERIFY2(back.failed.isEmpty(), "the change was made, and its Undo failed");
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
    if (fixture.contains("info title"))
        QVERIFY2(bytesOf(path).contains("info title"), "the INFO chunk was taken out");
}

void TagUndoWholeTagsHostileTest::aWavWithTwoInfoChunksIsRefusedAtTheFirstWrite_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("a Title edit") << QStringLiteral("title");
    QTest::newRow("Remove Tags (All tags)") << QStringLiteral("remove");
}

void TagUndoWholeTagsHostileTest::aWavWithTwoInfoChunksIsRefusedAtTheFirstWrite()
{
    // x13: Undo keeps one INFO chunk; a file with two would lose the second, so the write is
    // refused before anything is written.
    QFETCH(QString, how);
    const QList<QByteArray> parts = wavParts();
    const QByteArray fixture = riffOf(parts.at(0) + infoWith({ { "INAM", "info title" } })
        + infoWith({ { "ICMT", "second chunk" } }) + parts.at(1) + parts.at(2));
    const QString path = place("x13.wav");
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, hostileChange(how, path));
    undo.end();
    QVERIFY(wrote.status != WriteResult::Status::Ok);
    QVERIFY(!wrote.ok());
    QCOMPARE(bytesOf(path), fixture);
    QVERIFY(!undo.canUndo());
}

void TagUndoWholeTagsHostileTest::aWavWithInfoAndNoId3ChunkComesBackByteForByte_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("a Title edit") << QStringLiteral("title");
    QTest::newRow("Remove Tags (All tags)") << QStringLiteral("remove");
}

void TagUndoWholeTagsHostileTest::aWavWithInfoAndNoId3ChunkComesBackByteForByte()
{
    // w02, the common ripper's shape: INFO and no ID3 chunk. The change makes an ID3 chunk; the
    // file had none, so Undo takes it out, and the file is as it was.
    QFETCH(QString, how);
    const QList<QByteArray> parts = wavParts();
    const QByteArray fixture = riffOf(parts.at(0)
        + infoWith({ { "INAM", "info title" }, { "IART", "info artist!" }, { "ICMT", "a note" } })
        + parts.at(1));
    const QString path = place("w02.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("info title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, hostileChange(how, path)).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(tagsOf(path).fields, before.fields);
    QCOMPARE(bytesOf(path), fixture);
}

void TagUndoWholeTagsHostileTest::anMp3WithApeAndNoId3v2HasNoId3v2AfterUndo()
{
    // The same rule for an MP3 whose only tag is APEv2 (the ID3v1 tag is a copy every save writes,
    // and is not looked at here).
    const QString path = place("a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    QVERIFY(id3Only(path, { }));
    put(path, bytesOf(path) + apeTag(kApeItems));
    const QByteArray ape = apeOf(path);
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("ape title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Title edit"));
    QCOMPARE(int(undo.write(path, hostileChange(QStringLiteral("title"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(bytesOf(path).startsWith("ID3"));
    QCOMPARE(undo.undo().failed, QStringList());
    QVERIFY2(!bytesOf(path).startsWith("ID3"), "an ID3v2 tag the file did not have is left");
    QCOMPARE(apeOf(path), ape);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsHostileTest::anInfoChunkOfOddSizeComesBackWithItsPadByte()
{
    // M2: an INFO chunk whose size is odd is followed by a pad byte; it comes back with it.
    const QList<QByteArray> parts = wavParts();
    const QByteArray odd = QByteArray("INFO") + "INAM" + le32(3) + QByteArray("ab\0", 3); // 15 bytes
    const QByteArray info = QByteArray("LIST") + le32(quint32(odd.size())) + odd + '\0';
    const QByteArray fixture = riffOf(parts.at(0) + info + parts.at(1) + parts.at(2));
    const QString path = place("odd.wav");
    put(path, fixture);
    QCOMPARE(infoOf(path), info);
    const QStringList ids = chunkIds(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const auto saveAndStrip = [](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        stripInfo(file);
        return wrote;
    };
    QCOMPARE(int(undo.write(path, hostileChange(QStringLiteral("title"), path), saveAndStrip).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(infoOf(path), QByteArray());
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(infoOf(path), info);
    QCOMPARE(chunkIds(path), ids);
    const QByteArray after = bytesOf(path);
    QCOMPARE(qFromLittleEndian<quint32>(after.constData() + 4), quint32(after.size() - 8));
}

void TagUndoWholeTagsHostileTest::anApeTagComesBackBeforeTheId3v1Tag()
{
    // M4: the APEv2 tag goes back where it was, before the ID3v1 tag at the end.
    const QString path = place("v1.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    QVERIFY(id3Only(path, { text("TIT2", "id3 title") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("id3 title"));
    const QByteArray ape = apeOf(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const auto removeAndStrip = [](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        setApe(file, QByteArray());
        return wrote;
    };
    QCOMPARE(int(undo.write(path, hostileChange(QStringLiteral("remove"), path), removeAndStrip).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    const QByteArray after = bytesOf(path);
    QVERIFY(after.size() > 128 + ape.size());
    QCOMPARE(after.mid(after.size() - 128, 3), QByteArray("TAG"));
    QCOMPARE(after.mid(after.size() - 128 - ape.size(), ape.size()), ape);
}

QTEST_MAIN(TagUndoWholeTagsHostileTest)
#include "tst_tagundo_wholetags_hostile.moc"
