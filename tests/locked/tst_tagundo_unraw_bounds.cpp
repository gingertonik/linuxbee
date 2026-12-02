// UNDO-WHOLE-b round 2 (locked by the planner, from the review of fix-undo-whole-b, 12-02).
//
// UN-RAW 1, a field kept whole or by values: a field whose keys cannot all be kept by name is kept by
// values alone, every key of it. An MP3's Grouping held by an iTunes GRP1 frame (read as GROUPING),
// with no TIT1 (WORK, Grouping's home in ID3v2): GRP1 is no frame the put-back makes again, so
// GROUPING could not be kept by name while WORK was kept by its entries (none). Undo wrote the value
// to WORK, skipped it as a key kept by entries, then took WORK's entries out: the value was gone, and
// Undo said `restored`. (The reviewer's test, rows as proposed.)
//
// UN-RAW 2, bounded: Undo takes out only the entries that read into a kept key. Two rows hold the
// widenings no older row caught: an ID3v2 put-back that takes out every frame of the same frame ID
// (a described lyrics frame in another language beside the plain one), and an APEv2 put-back that
// takes out every text item (WavPack, an edit of Title).
//
// The oracle is the tag library itself, never linuxBee's reader alone.
#include <QtTest>

#include <taglib/apeitem.h>
#include <taglib/apetag.h>
#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/textidentificationframe.h>
#include <taglib/unsynchronizedlyricsframe.h>
#include <taglib/wavpackfile.h>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

const char *const kGrouping = "My Grouping";

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

// Every text the ID3v2 tag's text frames hold, by the tag library.
QStringList frameTexts(const QString &path)
{
    QStringList out;
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    if (!file.isValid() || !file.hasID3v2Tag())
        return out;
    for (TagLib::ID3v2::Frame *frame : file.ID3v2Tag()->frameList()) {
        if (auto *text = dynamic_cast<TagLib::ID3v2::TextIdentificationFrame *>(frame)) {
            for (const TagLib::String &s : text->fieldList())
                out << QString::fromStdString(s.to8Bit(true));
        }
    }
    return out;
}

// Every lyrics frame of the ID3v2 tag, by the tag library: "language|description|text".
QStringList lyricsFrames(const QString &path)
{
    QStringList out;
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    if (!file.isValid() || !file.hasID3v2Tag())
        return out;
    for (TagLib::ID3v2::Frame *frame : file.ID3v2Tag()->frameList("USLT")) {
        if (auto *l = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame *>(frame)) {
            const TagLib::ByteVector lang = l->language();
            out << QString::fromLatin1(lang.data(), int(lang.size())) + u'|'
                    + QString::fromStdString(l->description().to8Bit(true)) + u'|'
                    + QString::fromStdString(l->text().to8Bit(true));
        }
    }
    out.sort();
    return out;
}

// Every text item of a WavPack file's APEv2 tag, by the tag library: "Key=value" per value, the key
// in the file's own letters, sorted.
QStringList apeItems(const QString &path)
{
    QStringList out;
    TagLib::WavPack::File file(QFile::encodeName(path).constData(), false);
    if (!file.isValid() || !file.APETag(false))
        return out;
    for (const auto &item : file.APETag(false)->itemListMap()) {
        if (item.second.type() != TagLib::APE::Item::Text)
            continue;
        const QString key = QString::fromStdString(item.second.key().to8Bit(true));
        for (const TagLib::String &v : item.second.values())
            out << key + u'=' + QString::fromStdString(v.to8Bit(true));
    }
    out.sort();
    return out;
}

} // namespace

class TagUndoUnrawBoundsTest : public QObject {
    Q_OBJECT
private slots:
    void undoGivesBackAGroupingHeldByGrp1_data();
    void undoGivesBackAGroupingHeldByGrp1();
    void undoKeepsALyricsFrameOfAnotherDescription();
    void undoKeepsTheOtherApeItems();

private:
    QString grp1Copy(int version);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

// A copy of basic.mp3 whose Grouping is a GRP1 frame alone, saved as ID3v2.`version`.
QString TagUndoUnrawBoundsTest::grp1Copy(int version)
{
    const QString target = m_dir.filePath(QStringLiteral("%1-grp1.mp3").arg(++m_counter));
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), target))
        return { };
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    TagLib::MPEG::File file(QFile::encodeName(target).constData(), false);
    TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
    tag->removeFrames("TIT1");
    tag->removeFrames("GRP1");
    auto *frame = new TagLib::ID3v2::TextIdentificationFrame("GRP1", TagLib::String::UTF8);
    frame->setText(TagLib::String(kGrouping, TagLib::String::UTF8));
    tag->addFrame(frame);
    if (!file.save(TagLib::MPEG::File::ID3v2, TagLib::File::StripNone,
            version == 3 ? TagLib::ID3v2::v3 : TagLib::ID3v2::v4))
        return { };
    return target;
}

void TagUndoUnrawBoundsTest::undoGivesBackAGroupingHeldByGrp1_data()
{
    QTest::addColumn<int>("version");
    QTest::addColumn<bool>("removeAll");
    QTest::newRow("ID3v2.4, Remove Tags (All tags)") << 4 << true;
    QTest::newRow("ID3v2.3, Remove Tags (All tags)") << 3 << true;
    QTest::newRow("ID3v2.4, an edit of Grouping") << 4 << false;
    QTest::newRow("ID3v2.3, an edit of Grouping") << 3 << false;
}

void TagUndoUnrawBoundsTest::undoGivesBackAGroupingHeldByGrp1()
{
    QFETCH(int, version);
    QFETCH(bool, removeAll);
    QVERIFY(m_dir.isValid());
    const QString path = grp1Copy(version);
    QVERIFY(!path.isEmpty());
    const QString grouping = QString::fromUtf8(kGrouping);
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Grouping")), QStringList { grouping });
    QVERIFY(frameTexts(path).contains(grouping));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    TagChanges change;
    if (removeAll) {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    } else {
        change.fields.insert(QStringLiteral("Grouping"), { QStringLiteral("Edited") });
    }
    undo.begin(QStringLiteral("Change"));
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(tagsOf(path).fields.value(QStringLiteral("Grouping")) != QStringList { grouping });

    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Grouping")), QStringList { grouping });
    QVERIFY2(frameTexts(path).contains(grouping), qPrintable(frameTexts(path).join(u'|')));
}

// UN-RAW 2, bounded (ID3v2): an edit of Lyrics, then Undo. The plain lyrics frame comes back, and the
// described one in another language, which does not read into LYRICS, is never taken out.
void TagUndoUnrawBoundsTest::undoKeepsALyricsFrameOfAnotherDescription()
{
    QVERIFY(m_dir.isValid());
    const QString path = m_dir.filePath(QStringLiteral("lyrics-two.mp3"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    {
        TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
        TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
        tag->removeFrames("USLT");
        auto *plain = new TagLib::ID3v2::UnsynchronizedLyricsFrame(TagLib::String::UTF8);
        plain->setLanguage(TagLib::ByteVector("eng", 3));
        plain->setText(TagLib::String("Plain words", TagLib::String::UTF8));
        tag->addFrame(plain);
        auto *other = new TagLib::ID3v2::UnsynchronizedLyricsFrame(TagLib::String::UTF8);
        other->setLanguage(TagLib::ByteVector("deu", 3));
        other->setDescription(TagLib::String("Strophe", TagLib::String::UTF8));
        other->setText(TagLib::String("Hallo Welt", TagLib::String::UTF8));
        tag->addFrame(other);
        QVERIFY(file.save(TagLib::MPEG::File::ID3v2, TagLib::File::StripNone, TagLib::ID3v2::v4));
    }
    const QStringList before = lyricsFrames(path);
    QCOMPARE(before, QStringList({ QStringLiteral("deu|Strophe|Hallo Welt"),
                         QStringLiteral("eng||Plain words") }));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    TagChanges change;
    change.fields.insert(QStringLiteral("Lyrics"), { QStringLiteral("Edited") });
    undo.begin(QStringLiteral("Change"));
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(lyricsFrames(path).contains(QStringLiteral("deu|Strophe|Hallo Welt")));

    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(lyricsFrames(path), before);
}

// UN-RAW 2, bounded (APEv2): an edit of Title, then Undo, on WavPack. Every text item comes back by
// its key, in its letters, with its text; none that does not read into TITLE is taken out.
void TagUndoUnrawBoundsTest::undoKeepsTheOtherApeItems()
{
    QVERIFY(m_dir.isValid());
    const QString path = m_dir.filePath(QStringLiteral("basic.wv"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.wv"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    const QStringList before = apeItems(path);
    QVERIFY2(before.size() >= 4, qPrintable(before.join(u'|')));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("Edited") });
    undo.begin(QStringLiteral("Change"));
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();

    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(apeItems(path), before);
}

QTEST_MAIN(TagUndoUnrawBoundsTest)
#include "tst_tagundo_unraw_bounds.moc"
