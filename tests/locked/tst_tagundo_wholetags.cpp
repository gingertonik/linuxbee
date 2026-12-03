// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG: Undo keeps an MP3's APEv2 tag and a WAV's RIFF INFO chunk
// whole, by their bytes, and the put-back gives them back exactly: where a save rewrote them, where
// one was taken out, and where none was there). Written by the planner, not the builder. The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG, UN-RAW), tag-writing.md (W-PUTBACK-ID3).
// The owner's ruling of 12-02: Remove Tags (All tags) is to take out an MP3's APEv2 tag and a WAV's
// INFO chunk, after a package that lets Undo keep and give back those tags in full. Rows that take a
// tag out do it in a writer given to TagUndo::write, after the save, as the removal will. The tags
// here are made byte by byte by this test, so the test reads them by their bytes, not through
// linuxBee. Each row works on a copy of a fixture.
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

QByteArray infoChunk()
{
    const auto sub = [](const QByteArray &id, QByteArray value) {
        value += '\0';
        QByteArray out = id + le32(quint32(value.size())) + value;
        if (value.size() & 1)
            out += '\0';
        return out;
    };
    // An odd-sized value, so the chunk carries a pad byte.
    const QByteArray items = sub("INAM", "info title") + sub("IART", "info artist!") + sub("ICMT", "x");
    return QByteArray("LIST") + le32(quint32(items.size() + 4)) + "INFO" + items;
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

QStringList id3Frames(const QString &path)
{
    QStringList out;
    const QByteArray name = QFile::encodeName(path);
    TagLib::ID3v2::Tag *tag = nullptr;
    std::unique_ptr<TagLib::File> file;
    if (path.endsWith(QLatin1String(".wav"))) {
        auto *wav = new TagLib::RIFF::WAV::File(name.constData(), false);
        file.reset(wav);
        tag = wav->hasID3v2Tag() ? wav->ID3v2Tag() : nullptr;
    } else {
        auto *mpeg = new TagLib::MPEG::File(name.constData(), false);
        file.reset(mpeg);
        tag = mpeg->hasID3v2Tag() ? mpeg->ID3v2Tag() : nullptr;
    }
    if (!tag)
        return out;
    const auto text = [](const TagLib::String &s) { return QString::fromStdString(s.to8Bit(true)); };
    for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
        const QString id = QString::fromLatin1(frame->frameID().data(), 4);
        if (auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame))
            out << QStringLiteral("TXXX:") + text(user->description()) + u'=' + text(user->fieldList().back());
        else if (auto *comment = dynamic_cast<TagLib::ID3v2::CommentsFrame *>(frame))
            out << QStringLiteral("COMM:") + text(comment->description()) + u':'
                    + QString::fromLatin1(comment->language().data(), 3) + u'=' + text(comment->text());
        else
            out << id + u'=' + text(frame->toString());
    }
    out.sort();
    return out;
}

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

TagLib::ID3v2::Frame *user(const char *description, const char *value)
{
    auto *frame = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
    frame->setDescription(description);
    frame->setText(value);
    return frame;
}

TagLib::ID3v2::Frame *comment(const char *description, const char *value)
{
    auto *frame = new TagLib::ID3v2::CommentsFrame(TagLib::String::UTF8);
    frame->setLanguage(TagLib::ByteVector("eng", 3));
    frame->setDescription(TagLib::String(description, TagLib::String::UTF8));
    frame->setText(TagLib::String(value, TagLib::String::UTF8));
    return frame;
}

// Items in an order the tag library does not keep (it sorts them when it saves).
const QList<QPair<QByteArray, QByteArray>> kApeItems
    = { { "Title", "ape title" }, { "Artist", "ape artist" }, { "Album", "ape album" } };

TagChanges changeFor(const QString &how, const QString &path)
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

class TagUndoWholeTagsTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void undoGivesBackTheApeTagByteForByte_data();
    void undoGivesBackTheApeTagByteForByte();
    void anApeTagTakenOutComesBackWhole();
    void noApeTagComesBackWhereThereWasNone();
    void undoGivesBackTheInfoChunkInItsPlace_data();
    void undoGivesBackTheInfoChunkInItsPlace();
    void twoCommentFramesBesideAnApeTagComeBackByName();
    void twoCommentFramesBesideAnInfoChunkComeBackByName();
    void anApeTagThatIsTheOnlyTagComesBackAfterItIsTakenOut();
    void twoWritesInOneStepGiveBackWhatTheFirstFound();
    void aRatingTextBesideApeAndId3v1ComesBack_data();
    void aRatingTextBesideApeAndId3v1ComesBack();
    void aPutBackStartsFromWhatTheId3v2TagHolds();

private:
    QString copy(const char *fixture);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagUndoWholeTagsTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagUndoWholeTagsTest::copy(const char *fixture)
{
    const QString target = m_work + QLatin1Char('/') + QLatin1String(fixture);
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagUndoWholeTagsTest::undoGivesBackTheApeTagByteForByte_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("a Title edit") << QStringLiteral("title");
    QTest::newRow("a Rating clear") << QStringLiteral("rating");
    QTest::newRow("Remove Tags (All tags)") << QStringLiteral("remove");
}

void TagUndoWholeTagsTest::undoGivesBackTheApeTagByteForByte()
{
    // Every save rewrites the APEv2 tag (the tag library sorts its items). Undo gives it back as
    // it was, byte for byte, beside the ID3v2 tag it gives back.
    QFETCH(QString, how);
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title"), user("RATING", "80") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("id3 title"));
    const QByteArray ape = apeOf(path);
    QCOMPARE(ape, apeTag(kApeItems));
    const QStringList frames = id3Frames(path);
    const TrackTags before = tagsOf(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, changeFor(how, path)).status), int(WriteResult::Status::Ok));
    undo.end();
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(apeOf(path), ape);
    QCOMPARE(id3Frames(path), frames);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsTest::anApeTagTakenOutComesBackWhole()
{
    // The removal to come: the writer takes the APEv2 tag out after the save; Undo gives it back.
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("id3 title"));
    const QByteArray ape = apeOf(path);
    const QStringList frames = id3Frames(path);
    const TrackTags before = tagsOf(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const auto removeAndStrip = [](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        setApe(file, QByteArray());
        return wrote;
    };
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("remove"), path), removeAndStrip).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(apeOf(path), QByteArray());
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(apeOf(path), ape);
    // Nothing else changes: nothing of the APEv2 tag is written into the ID3v2 tag.
    QCOMPARE(id3Frames(path), frames);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsTest::noApeTagComesBackWhereThereWasNone()
{
    // "None if it had none": an APEv2 tag that came after the change goes with its Undo.
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title") }));
    const QStringList frames = id3Frames(path);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const auto saveAndAdd = [](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        setApe(file, apeTag(kApeItems));
        return wrote;
    };
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("title"), path), saveAndAdd).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(apeOf(path), apeTag(kApeItems));
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(apeOf(path), QByteArray());
    QCOMPARE(id3Frames(path), frames);
}

void TagUndoWholeTagsTest::undoGivesBackTheInfoChunkInItsPlace_data()
{
    QTest::addColumn<QString>("how");
    QTest::addColumn<bool>("strip");
    QTest::newRow("a Title edit, INFO left") << QStringLiteral("title") << false;
    QTest::newRow("a Title edit, INFO taken out") << QStringLiteral("title") << true;
    QTest::newRow("Remove Tags (All tags), INFO taken out") << QStringLiteral("remove") << true;
}

void TagUndoWholeTagsTest::undoGivesBackTheInfoChunkInItsPlace()
{
    // A WAV with its INFO chunk before the data, as some taggers write it, and a pad byte.
    QFETCH(QString, how);
    QFETCH(bool, strip);
    const QString path = copy("basic.wav");
    QList<Chunk> parts = chunks(bytesOf(path));
    QVERIFY(parts.size() >= 2);
    parts.insert(1, { QByteArray("LIST/INFO"), infoChunk() });
    put(path, riff(parts));
    const QByteArray info = infoOf(path);
    QCOMPARE(info, infoChunk());
    const QStringList ids = chunkIds(path);
    QCOMPARE(ids.at(1), QStringLiteral("LIST/INFO"));
    const QStringList frames = id3Frames(path);
    const TrackTags before = tagsOf(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const auto saveAndStrip = [strip](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        if (strip)
            stripInfo(file);
        return wrote;
    };
    QCOMPARE(int(undo.write(path, changeFor(how, path), saveAndStrip).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(infoOf(path), info);
    QCOMPARE(chunkIds(path), ids);
    const QByteArray after = bytesOf(path);
    QCOMPARE(qFromLittleEndian<quint32>(after.constData() + 4), quint32(after.size() - 8));
    QCOMPARE(id3Frames(path), frames);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsTest::twoCommentFramesBesideAnApeTagComeBackByName()
{
    // Corpus mp3-id3v2.4/0001: an MP3 with an APEv2 tag and two comment frames. Kept by values,
    // they came back as one; with the APEv2 tag kept whole, the ID3v2 entries are kept by name.
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title"), comment("", "https://example.invalid"),
                              comment("ID3v1 Comment", "https://example.invalid") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("id3 title"));
    const QStringList frames = id3Frames(path);
    QVERIFY2(frames.contains(QStringLiteral("COMM:ID3v1 Comment:eng=https://example.invalid")),
        qPrintable(frames.join(u'|')));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("remove"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(id3Frames(path), frames);
}

void TagUndoWholeTagsTest::twoCommentFramesBesideAnInfoChunkComeBackByName()
{
    // The same for a WAV with an INFO chunk: its ID3 chunk's entries are kept by name.
    const QString path = copy("basic.wav");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title"), comment("", "https://example.invalid"),
                              comment("ID3v1 Comment", "https://example.invalid") }));
    QList<Chunk> parts = chunks(bytesOf(path));
    parts.insert(1, { QByteArray("LIST/INFO"), infoChunk() });
    put(path, riff(parts));
    const QStringList frames = id3Frames(path);
    QVERIFY2(frames.contains(QStringLiteral("COMM:ID3v1 Comment:eng=https://example.invalid")),
        qPrintable(frames.join(u'|')));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("remove"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(id3Frames(path), frames);
    QCOMPARE(infoOf(path), infoChunk());
}

void TagUndoWholeTagsTest::anApeTagThatIsTheOnlyTagComesBackAfterItIsTakenOut()
{
    // An MP3 whose only tag is APEv2, as the coming removal will leave it after Remove Tags: the
    // reader then shows nothing, so the put-back differs from the file only in the kept tag, and
    // that is a change, not "unchanged".
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { }));
    put(path, bytesOf(path) + apeTag(kApeItems));
    const QByteArray ape = apeOf(path);
    QCOMPARE(ape, apeTag(kApeItems));
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("ape title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const auto removeAndStrip = [](const QString &file, const TagChanges &changes) {
        const WriteResult wrote = writeTags(file, changes);
        setApe(file, QByteArray());
        return wrote;
    };
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("remove"), path), removeAndStrip).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Title")), QStringList());
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(apeOf(path), ape);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsTest::twoWritesInOneStepGiveBackWhatTheFirstFound()
{
    // One step writes the file twice, the second putting the Title back: what the reader shows
    // is then as before, but each save rewrote the APEv2 tag. The step keeps the tag as the first
    // write found it, and the put-back, which differs from the file only in that tag, gives it
    // back.
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("id3 title"));
    const QByteArray ape = apeOf(path);
    const QStringList frames = id3Frames(path);

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("two edits"));
    TagChanges there;
    there.fields.insert(QStringLiteral("Title"), { QStringLiteral("for a moment") });
    QCOMPARE(int(undo.write(path, there).status), int(WriteResult::Status::Ok));
    TagChanges back;
    back.fields.insert(QStringLiteral("Title"), { QStringLiteral("id3 title") });
    QCOMPARE(int(undo.write(path, back).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(apeOf(path) != ape); // the tag library sorted the items
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(apeOf(path), ape);
    QCOMPARE(id3Frames(path), frames);
}

void TagUndoWholeTagsTest::aRatingTextBesideApeAndId3v1ComesBack_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("a Rating clear") << QStringLiteral("rating");
    QTest::newRow("Remove Tags (All tags)") << QStringLiteral("remove");
}

void TagUndoWholeTagsTest::aRatingTextBesideApeAndId3v1ComesBack()
{
    // The review's m13: the ID3v2 tag holds only TXXX:RATING; the APEv2 and ID3v1 tags hold a
    // Title. Undo gives back the ID3v2 tag exactly and the APEv2 tag whole, and the file reads as
    // before. (The ID3v1 tag is a copy of the ID3v2 tag that every save writes; known and left.)
    QFETCH(QString, how);
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { user("RATING", "80") }));
    put(path, bytesOf(path) + apeTag(kApeItems) + id3v1("ape title"));
    const QByteArray ape = apeOf(path);
    const QStringList frames = id3Frames(path);
    QCOMPARE(frames, QStringList { QStringLiteral("TXXX:RATING=80") });
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, changeFor(how, path)).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(id3Frames(path), frames);
    QCOMPARE(apeOf(path), ape);
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsTest::aPutBackStartsFromWhatTheId3v2TagHolds()
{
    // §85 item 3: a put-back that started from nothing would drop the Title a Rating clear never
    // named.
    const QString path = copy("basic.mp3");
    QVERIFY(id3Only(path, { text("TIT2", "id3 title"), user("RATING", "80") }));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Rating clear"));
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("rating"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(id3Frames(path),
        QStringList({ QStringLiteral("TIT2=id3 title"), QStringLiteral("TXXX:RATING=80") }));
}

QTEST_MAIN(TagUndoWholeTagsTest)
#include "tst_tagundo_wholetags.moc"
