// LOCKED ACCEPTANCE TEST (tag undo: Undo gives back the file's entries whole, by name: hidden second
// entries of a field, a hidden total, several frames of one field, names in their own spelling).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md, UN-RAW; docs/spec/tag-writing.md, W-PUTBACK-ENTRIES and
// W-FREEFORM-ANY. Measured on main 487248d (logs/reply-to-orchestrator-72.md, section 58), every one
// reported Ok and "restored":
//   - MP4 ~length and a second freeform BPM were gone after Remove Tags (All tags) and Undo;
//   - Vorbis DISCTOTAL beside TOTALDISCS was gone;
//   - ID3 TRCK "2/12" beside TXXX:TRACKTOTAL "9" came back "2/9", the 12 gone, after an edit of
//     Track# and Undo too;
//   - three USLT frames came back as one, the text three times over;
//   - names came back in other spellings and languages (TXXX:mykey as MYKEY, COMM in German as
//     COMM in XXX, TXXX:MOOD as TMOO).
// The twohomes fixtures (a field under two of its names) join since fix-81 lets Remove Tags take
// the second names out (2026-12-01).
// And the stuck Undo of the M4A-RAW round 2 review (17:49): a shown `rawonly` beside a hidden raw
// `RAWONLY`, then Remove Tags (All tags), then Undo, was refused for the whole file for ever.
//
// The oracle is the tag library itself, read here and not through linuxBee: every entry of the
// file, by its name as stored (an ID3v2 frame's ID with its description or language, an MPEG-4
// item's name, a Vorbis field's name, an APEv2 item's key) with its text. Not compared, by the
// spec's Known and left: the order of entries, text encodings, frame flags, the letters of a Vorbis
// field's name (the format defines them as one name in any letters, and the tag library upper-cases
// them on reading), and the COMM frame described "ID3v1 Comment" that every MP3 save adds today
// (the planner's 2g list, item 15).
//
// Every case works on copies of fixtures in a temporary folder.
#include <QtTest>

#include <taglib/apefile.h>
#include <taglib/apetag.h>
#include <taglib/attachedpictureframe.h>
#include <taglib/commentsframe.h>
#include <taglib/fileref.h>
#include <taglib/flacfile.h>
#include <taglib/id3v2tag.h>
#include <taglib/mp4file.h>
#include <taglib/mp4tag.h>
#include <taglib/mpegfile.h>
#include <taglib/opusfile.h>
#include <taglib/popularimeterframe.h>
#include <taglib/textidentificationframe.h>
#include <taglib/unsynchronizedlyricsframe.h>
#include <taglib/vorbisfile.h>
#include <taglib/wavpackfile.h>
#include <taglib/xiphcomment.h>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

QString q(const TagLib::String &s)
{
    return QString::fromStdString(s.to8Bit(true));
}

QString q(const TagLib::StringList &list)
{
    QStringList out;
    for (const TagLib::String &s : list)
        out << q(s);
    return out.join(QStringLiteral("\x1f"));
}

QString hex(const TagLib::ByteVector &bytes)
{
    return QString::fromLatin1(QByteArray(bytes.data(), int(bytes.size())).toHex());
}

void id3Entries(TagLib::ID3v2::Tag *tag, QStringList &out)
{
    for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
        const QString id = QString::fromLatin1(QByteArray(frame->frameID().data(), int(frame->frameID().size())));
        if (auto *t = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame)) {
            TagLib::StringList values = t->fieldList();
            if (!values.isEmpty())
                values.erase(values.begin()); // the description
            out << id + QLatin1Char(':') + q(t->description()) + QLatin1Char('=') + q(values);
        } else if (auto *c = dynamic_cast<TagLib::ID3v2::CommentsFrame *>(frame)) {
            if (q(c->description()) == QLatin1String("ID3v1 Comment"))
                continue; // the planner's 2g list, item 15: not compared
            out << id + QLatin1Char(':') + q(c->description()) + QLatin1Char(':')
                    + QString::fromLatin1(QByteArray(c->language().data(), int(c->language().size()))) + QLatin1Char('=')
                    + q(c->text());
        } else if (auto *u = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame *>(frame)) {
            out << id + QLatin1Char(':') + q(u->description()) + QLatin1Char(':')
                    + QString::fromLatin1(QByteArray(u->language().data(), int(u->language().size()))) + QLatin1Char('=')
                    + q(u->text());
        } else if (auto *p = dynamic_cast<TagLib::ID3v2::AttachedPictureFrame *>(frame)) {
            out << id + QLatin1Char(':') + QString::number(int(p->type())) + QLatin1Char(':') + q(p->description())
                    + QLatin1Char('=') + QString::number(p->picture().size());
        } else if (auto *r = dynamic_cast<TagLib::ID3v2::PopularimeterFrame *>(frame)) {
            out << id + QLatin1Char(':') + q(r->email()) + QLatin1Char('=') + QString::number(r->rating());
        } else if (auto *x = dynamic_cast<TagLib::ID3v2::TextIdentificationFrame *>(frame)) {
            out << id + QLatin1Char('=') + q(x->fieldList());
        } else {
            out << id + QLatin1Char('=') + q(frame->toString());
        }
    }
}

QString mp4Value(const TagLib::MP4::Item &item)
{
    using T = TagLib::MP4::Item::Type;
    switch (item.type()) {
    case T::StringList:
        return q(item.toStringList());
    case T::IntPair:
        return QStringLiteral("%1/%2").arg(item.toIntPair().first).arg(item.toIntPair().second);
    case T::Int:
        return QString::number(item.toInt());
    case T::UInt:
        return QString::number(item.toUInt());
    case T::LongLong:
        return QString::number(item.toLongLong());
    case T::Byte:
        return QString::number(item.toByte());
    case T::Bool:
        return item.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    case T::CoverArtList: {
        QStringList sizes;
        for (const TagLib::MP4::CoverArt &art : item.toCoverArtList())
            sizes << QString::number(art.data().size());
        return QStringLiteral("covers ") + sizes.join(QLatin1Char(','));
    }
    case T::ByteVectorList: {
        QStringList parts;
        for (const TagLib::ByteVector &bytes : item.toByteVectorList())
            parts << hex(bytes);
        return QStringLiteral("bytes ") + parts.join(QLatin1Char(','));
    }
    default:
        return QStringLiteral("type %1").arg(int(item.type()));
    }
}

// Every entry of the file, as "name=text", sorted (the order is not compared).
QStringList entriesOf(const QString &path)
{
    QStringList out;
    const QByteArray name = QFile::encodeName(path);
    TagLib::FileRef ref(name.constData(), false);
    TagLib::File *file = ref.file();
    if (!file) {
        out << QStringLiteral("NOT READ");
        return out;
    }
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file)) {
        if (mpeg->hasID3v2Tag())
            id3Entries(mpeg->ID3v2Tag(), out);
    } else if (auto *mp4 = dynamic_cast<TagLib::MP4::File *>(file)) {
        if (mp4->tag())
            for (const auto &entry : mp4->tag()->itemMap())
                out << q(entry.first) + QLatin1Char('=') + mp4Value(entry.second);
    } else if (auto *wv = dynamic_cast<TagLib::WavPack::File *>(file)) {
        if (wv->hasAPETag())
            for (const auto &entry : wv->APETag()->itemListMap()) {
                const TagLib::APE::Item &item = entry.second;
                out << q(item.key()) + QLatin1Char('=')
                        + (item.type() == TagLib::APE::Item::Binary ? QStringLiteral("binary %1").arg(item.binaryData().size())
                                                                    : q(item.values()));
            }
    } else {
        TagLib::Ogg::XiphComment *xiph = nullptr;
        if (auto *flac = dynamic_cast<TagLib::FLAC::File *>(file))
            xiph = flac->xiphComment(false);
        else if (auto *ogg = dynamic_cast<TagLib::Ogg::Vorbis::File *>(file))
            xiph = ogg->tag();
        else if (auto *opus = dynamic_cast<TagLib::Ogg::Opus::File *>(file))
            xiph = opus->tag();
        if (xiph)
            for (const auto &entry : xiph->fieldListMap())
                for (const TagLib::String &value : entry.second)
                    out << q(entry.first) + QLatin1Char('=') + q(value); // one entry per value
        if (auto *flac = dynamic_cast<TagLib::FLAC::File *>(file))
            out << QStringLiteral("pictures=%1").arg(flac->pictureList().size());
    }
    out.sort();
    return out;
}

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

// The lines of `a` that `b` lacks, and of `b` that `a` lacks, for a failure's message.
QString differences(const QStringList &before, const QStringList &after)
{
    QStringList lost = before, gained = after;
    for (const QString &line : after)
        lost.removeOne(line);
    for (const QString &line : before)
        gained.removeOne(line);
    return QStringLiteral("lost [%1] gained [%2]").arg(lost.join(QStringLiteral(" ; ")), gained.join(QStringLiteral(" ; ")));
}

} // namespace

class TagUndoUnrawTest : public QObject {
    Q_OBJECT
private slots:
    void removeAllThenUndoGivesBackEveryEntry_data();
    void removeAllThenUndoGivesBackEveryEntry();
    void anEditOfTrackThenUndoGivesBackTheHiddenTotal();
    void anUndoWhoseShownValuesAlreadyMatchStillGivesBackTheEntries();
    void theStuckUndoEndsAndTheHiddenRawItemsStayWhole();
    void aKeyTheFactoryHasNoItemForIsWrittenAsAFreeformItem();
    void aKeyThatCannotBeAFreeformNameFailsTheSave();

private:
    QString copy(const QString &fixture);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

QString TagUndoUnrawTest::copy(const QString &fixture)
{
    const QString target = m_dir.filePath(QStringLiteral("%1-%2").arg(++m_counter).arg(fixture));
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + fixture, target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagUndoUnrawTest::removeAllThenUndoGivesBackEveryEntry_data()
{
    QTest::addColumn<QString>("fixture");
    for (const char *name : { "unraw_length.m4a", "unraw_disctotal.flac", "unraw_tracktotal.mp3", "unraw_lyrics.mp3",
             "unraw_spelling.m4a", "unraw_txxx23.mp3", "unraw_spelling.wv", "unraw_spelling.ogg", "basic.opus",
             "basic.mp3", "basic.flac", "basic.m4a", "twohomes.mp3", "twohomes.flac",
             "twohomes.m4a", "twohomes-org.flac" })
        QTest::newRow(name) << QString::fromLatin1(name);
}

// UN-RAW: Remove Tags (All tags), then Undo, leaves every entry as it was, by name and text.
void TagUndoUnrawTest::removeAllThenUndoGivesBackEveryEntry()
{
    QFETCH(QString, fixture);
    QVERIFY(m_dir.isValid());
    const QString path = copy(fixture);
    const QStringList before = entriesOf(path);
    QVERIFY(!before.isEmpty() && before.first() != QLatin1String("NOT READ"));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    RemoveOptions all;
    all.allTags = true;
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult removed = undo.write(path, removeTags(tagsOf(path), all));
    undo.end();
    QCOMPARE(int(removed.status), int(WriteResult::Status::Ok));
    QVERIFY(entriesOf(path) != before);
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    const QStringList after = entriesOf(path);
    QVERIFY2(after == before, qPrintable(differences(before, after)));
}

// UN-RAW, the hidden total: an edit of Track# then Undo gives back TRCK "2/12" and TXXX:TRACKTOTAL
// "9", both as they were (main made TRCK "2/9" and dropped the TXXX).
void TagUndoUnrawTest::anEditOfTrackThenUndoGivesBackTheHiddenTotal()
{
    QVERIFY(m_dir.isValid());
    const QString path = copy(QStringLiteral("unraw_tracktotal.mp3"));
    const QStringList before = entriesOf(path);
    QVERIFY(before.contains(QStringLiteral("TRCK=2/12")));
    QVERIFY(before.contains(QStringLiteral("TXXX:TRACKTOTAL=9")));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    TagChanges change;
    change.fields.insert(QStringLiteral("Track#"), { QStringLiteral("3") });
    undo.begin(QStringLiteral("Edit"));
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Track#")), QStringList { QStringLiteral("3") });
    QCOMPARE(undo.undo().restored, QStringList { path });
    const QStringList after = entriesOf(path);
    QVERIFY2(after == before, qPrintable(differences(before, after)));
}

// UN-RAW and W-UNCHANGED: two writes to one file in one step, the second giving back the shown
// value the first took. The step keeps what the file held before the first. On Undo the shown
// values already match, but the entries do not (TRCK "2/9", no TXXX): Undo still puts them back.
void TagUndoUnrawTest::anUndoWhoseShownValuesAlreadyMatchStillGivesBackTheEntries()
{
    QVERIFY(m_dir.isValid());
    const QString path = copy(QStringLiteral("unraw_tracktotal.mp3"));
    const QStringList before = entriesOf(path);
    const QStringList shown = tagsOf(path).fields.value(QStringLiteral("Track Count"));
    QCOMPARE(shown, QStringList { QStringLiteral("9") });
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Edit"));
    TagChanges first;
    first.fields.insert(QStringLiteral("Track Count"), { QStringLiteral("5") });
    QCOMPARE(int(undo.write(path, first).status), int(WriteResult::Status::Ok));
    TagChanges second;
    second.fields.insert(QStringLiteral("Track Count"), shown);
    QCOMPARE(int(undo.write(path, second).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Track Count")), shown);
    QVERIFY(entriesOf(path) != before);
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    const QStringList after = entriesOf(path);
    QVERIFY2(after == before, qPrintable(differences(before, after)));
}

// UN-RAW, the stuck Undo (M4A-RAW round 2 review, item 1): Remove Tags (All tags) then Undo on a
// file with a shown `rawonly` beside a hidden raw `RAWONLY` (and `publisher` beside `PUBLISHER`)
// is not refused. Every shown tag comes back, under its own name, and each hidden raw item is in
// the file exactly once, byte for byte.
void TagUndoUnrawTest::theStuckUndoEndsAndTheHiddenRawItemsStayWhole()
{
    QVERIFY(m_dir.isValid());
    const QString path = copy(QStringLiteral("rawfree_whole.m4a"));
    const TrackTags shownBefore = tagsOf(path);
    const QStringList before = entriesOf(path);
    const QByteArray rawOnly("\x00\x00\x00\x01\x00\x00\x00\x00only\xe9", 13);
    const QByteArray rawPublisher("\x00\x00\x00\x01\x00\x00\x00\x00Hidd\xe9n", 14);
    QCOMPARE(bytesOf(path).count(rawOnly), 1);
    QCOMPARE(bytesOf(path).count(rawPublisher), 1);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    RemoveOptions all;
    all.allTags = true;
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(path, removeTags(shownBefore, all)).status), int(WriteResult::Status::Ok));
    undo.end();
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    const TrackTags shownAfter = tagsOf(path);
    QCOMPARE(shownAfter.fields, shownBefore.fields);
    QCOMPARE(shownAfter.other, shownBefore.other);
    QCOMPARE(bytesOf(path).count(rawOnly), 1);
    QCOMPARE(bytesOf(path).count(rawPublisher), 1);
    const QStringList after = entriesOf(path);
    QVERIFY2(after == before, qPrintable(differences(before, after)));
}

// W-FREEFORM-ANY: an MPEG-4 `other` key the tag library has no item for (`~LENGTH`) is written as a
// freeform item in Apple's name space, and read back; it is never said to be saved and then left
// out (main said Ok and wrote nothing).
void TagUndoUnrawTest::aKeyTheFactoryHasNoItemForIsWrittenAsAFreeformItem()
{
    QVERIFY(m_dir.isValid());
    const QString path = copy(QStringLiteral("basic.m4a"));
    TagChanges change;
    change.other.insert(QStringLiteral("~LENGTH"), { QStringLiteral("4:09") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(tagsOf(path).other.value(QStringLiteral("~LENGTH")), QStringList { QStringLiteral("4:09") });
    QVERIFY2(entriesOf(path).contains(QStringLiteral("----:com.apple.iTunes:~LENGTH=4:09")),
        qPrintable(entriesOf(path).join(QStringLiteral(" ; "))));
}

// W-FREEFORM-ANY: a key that cannot be written even as a freeform item (a `:` cannot be in its
// name) fails the save, and the file is as it was; it is never `Ok`.
void TagUndoUnrawTest::aKeyThatCannotBeAFreeformNameFailsTheSave()
{
    QVERIFY(m_dir.isValid());
    const QString path = copy(QStringLiteral("basic.m4a"));
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.other.insert(QStringLiteral("~A:B"), { QStringLiteral("x") });
    const WriteResult result = writeTags(path, change);
    QVERIFY2(result.status != WriteResult::Status::Ok, qPrintable(result.problems.join(u'|')));
    QVERIFY(bytesOf(path) == before);
}

QTEST_GUILESS_MAIN(TagUndoUnrawTest)
#include "tst_tagundo_unraw.moc"
