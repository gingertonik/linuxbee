// LOCKED ACCEPTANCE TEST (2g-rating-txxx: in an MP3 a Rating change takes out a TXXX:RATING frame
// that would be read as the Rating; `TXXX:` before an other key is refused with words). Written by
// the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-RATING, W-INVALID), tag-reading.md (R-RATING),
// tag-undo.md (UN-PUTBACK). The review of 2g-rating, items 1 and 2: in an MP3 whose Rating is held by
// `TXXX:RATING` with no POPM frame, `--clear Rating` said `saved` and left the frame, and Remove
// Tags (All tags) left the Rating on 19 of 19 such copies; `--clear-other TXXX:RATING` was taken
// and did nothing. Each row works on a copy of basic.mp3.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/popularimeterframe.h>
#include <taglib/textidentificationframe.h>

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

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

// The texts of the file's TXXX frames described RATING (any letters), and its POPM frames as
// "byte/counter", by the tag library.
QStringList textRatings(const QString &path)
{
    QStringList out;
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    if (!file.hasID3v2Tag())
        return out;
    for (TagLib::ID3v2::Frame *frame : file.ID3v2Tag()->frameList("TXXX")) {
        auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
        if (user && user->description().upper() == "RATING")
            out << QString::fromStdString(user->fieldList().back().to8Bit(true));
    }
    return out;
}

QStringList popms(const QString &path)
{
    QStringList out;
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    if (!file.hasID3v2Tag())
        return out;
    for (TagLib::ID3v2::Frame *frame : file.ID3v2Tag()->frameList("POPM")) {
        auto *popm = dynamic_cast<TagLib::ID3v2::PopularimeterFrame *>(frame);
        if (popm)
            out << QStringLiteral("%1/%2").arg(popm->rating()).arg(popm->counter());
    }
    return out;
}

// basic.mp3 with its POPM frames gone, a TXXX:RATING of 80 (four stars), and, when `popmCounter`
// is 0 or more, one POPM frame of 255 (five stars) with that counter, which wins (R-RATING).
bool make(const QString &path, int major, int popmCounter)
{
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
    tag->removeFrames("POPM");
    const TagLib::ID3v2::FrameList users = tag->frameList("TXXX"); // a copy: frames are removed
    for (TagLib::ID3v2::Frame *frame : users) {
        auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
        if (user && user->description().upper() == "RATING")
            tag->removeFrame(frame);
    }
    auto *text = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
    text->setDescription("RATING");
    text->setText("80");
    tag->addFrame(text);
    if (popmCounter >= 0) {
        auto *popm = new TagLib::ID3v2::PopularimeterFrame();
        popm->setRating(255);
        popm->setCounter(static_cast<unsigned int>(popmCounter));
        tag->addFrame(popm);
    }
    return file.save(TagLib::MPEG::File::ID3v2, TagLib::File::StripNone,
        major == 3 ? TagLib::ID3v2::v3 : TagLib::ID3v2::v4);
}

}

class TagWriteRatingTxxxTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void takingTheRatingOutTakesOutItsTextFrame_data();
    void takingTheRatingOutTakesOutItsTextFrame();
    void removeTagsAllTakesOutATextRating_data();
    void removeTagsAllTakesOutATextRating();
    void settingTheRatingLeavesNoOldText_data();
    void settingTheRatingLeavesNoOldText();
    void takingOutALonePopmTakesTheLosingTextToo();
    void aPopmWithACounterKeepsTheLosingText();
    void undoGivesBackTheTextRating();
    void anOtherKeyNamedWithTxxxIsRefused_data();
    void anOtherKeyNamedWithTxxxIsRefused();

private:
    void versions();
    QString copy();
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagWriteRatingTxxxTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

void TagWriteRatingTxxxTest::versions()
{
    QTest::addColumn<int>("major");
    QTest::newRow("ID3v2.4") << 4;
    QTest::newRow("ID3v2.3") << 3;
}

QString TagWriteRatingTxxxTest::copy()
{
    const QString target = m_work + QStringLiteral("/basic.mp3");
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagWriteRatingTxxxTest::takingTheRatingOutTakesOutItsTextFrame_data() { versions(); }

void TagWriteRatingTxxxTest::takingTheRatingOutTakesOutItsTextFrame()
{
    QFETCH(int, major);
    const QString path = copy();
    QVERIFY(make(path, major, -1));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
    QCOMPARE(textRatings(path), QStringList());
    QCOMPARE(popms(path), QStringList());
}

void TagWriteRatingTxxxTest::removeTagsAllTakesOutATextRating_data() { versions(); }

void TagWriteRatingTxxxTest::removeTagsAllTakesOutATextRating()
{
    QFETCH(int, major);
    const QString path = copy();
    QVERIFY(make(path, major, -1));
    RemoveOptions all;
    all.allTags = true;
    QCOMPARE(int(writeTags(path, removeTags(tagsOf(path), all)).status), int(WriteResult::Status::Ok));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
    QCOMPARE(textRatings(path), QStringList());
}

void TagWriteRatingTxxxTest::settingTheRatingLeavesNoOldText_data() { versions(); }

void TagWriteRatingTxxxTest::settingTheRatingLeavesNoOldText()
{
    // W-ONEHOME: the key the Rating was read from goes; the new Rating is the POPM frame.
    QFETCH(int, major);
    const QString path = copy();
    QVERIFY(make(path, major, -1));
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), { QStringLiteral("3") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    const TrackTags now = tagsOf(path);
    QCOMPARE(now.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("3") });
    QVERIFY(!now.other.contains(QStringLiteral("RATING")));
    QCOMPARE(textRatings(path), QStringList());
    QCOMPARE(popms(path), QStringList { QStringLiteral("128/0") });
}

void TagWriteRatingTxxxTest::takingOutALonePopmTakesTheLosingTextToo()
{
    // The lone POPM with a counter of 0 goes (W-RATING); the losing text would then be read as
    // the Rating, so it goes too. Before, the save said `saved` and the file read four stars.
    const QString path = copy();
    QVERIFY(make(path, 4, 0));
    const TrackTags was = tagsOf(path);
    QCOMPARE(was.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("5") });
    QCOMPARE(was.other.value(QStringLiteral("RATING")), QStringList { QStringLiteral("80") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
    QCOMPARE(popms(path), QStringList());
    QCOMPARE(textRatings(path), QStringList());
}

void TagWriteRatingTxxxTest::aPopmWithACounterKeepsTheLosingText()
{
    // Control: a POPM with a counter stays (byte 0); the text still loses to it and stays, shown.
    const QString path = copy();
    QVERIFY(make(path, 4, 5));
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    const TrackTags now = tagsOf(path);
    QCOMPARE(now.fields.value(QStringLiteral("Rating")), QStringList());
    QCOMPARE(now.other.value(QStringLiteral("RATING")), QStringList { QStringLiteral("80") });
    QCOMPARE(popms(path), QStringList { QStringLiteral("0/5") });
    QCOMPARE(textRatings(path), QStringList { QStringLiteral("80") });
}

void TagWriteRatingTxxxTest::undoGivesBackTheTextRating()
{
    // UN-PUTBACK: the put-back gives the frame back; the rule does not take it out again.
    const QString path = copy();
    QVERIFY(make(path, 4, -1));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Clear the Rating"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(textRatings(path), QStringList());
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(textRatings(path), QStringList { QStringLiteral("80") });
    QCOMPARE(popms(path), QStringList());
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
}

void TagWriteRatingTxxxTest::anOtherKeyNamedWithTxxxIsRefused_data()
{
    QTest::addColumn<bool>("beside");
    QTest::newRow("alone") << false;
    QTest::newRow("beside a change") << true;
}

void TagWriteRatingTxxxTest::anOtherKeyNamedWithTxxxIsRefused()
{
    QFETCH(bool, beside);
    const QString path = copy();
    QVERIFY(make(path, 4, -1));
    const QByteArray before = bytesOf(path);
    TagChanges change;
    if (beside)
        change.fields.insert(QStringLiteral("Comment"), { QStringLiteral("rv") });
    change.other.insert(QStringLiteral("TXXX:Rating"), QStringList());
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems,
        QStringList({ QStringLiteral(
            "TXXX:Rating: an other key is named without TXXX: (here, Rating)") }));
    QVERIFY(bytesOf(path) == before);
}

QTEST_MAIN(TagWriteRatingTxxxTest)
#include "tst_tagwrite_rating_txxx.moc"
