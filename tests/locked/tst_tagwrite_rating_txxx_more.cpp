// LOCKED ACCEPTANCE TEST (2g-rating-txxx round 2: Undo gives back a TXXX:RATING by its values where
// it cannot keep it by name; only a text that reads as a rating is taken out; the review's extra
// rows). Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/tag-writing.md (W-RATING), tag-undo.md (UN-RAW), tag-reading.md
// (R-RATING). The review of 2g-rating-txxx round 1: an MP3 that also has an APEv2 tag (corpus
// 0001; 63 of 2,000 rated copies) lost its TXXX:RATING through a change and its Undo, because
// Undo keeps entries by name only where storageEntriesCover() holds; rule (a), ruled 12-02. Its
// item 3: a set took out a TXXX:RATING=abc that is not a rating. Each row works on a copy.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <taglib/apetag.h>
#include <taglib/id3v2tag.h>
#include <taglib/infotag.h>
#include <taglib/mpegfile.h>
#include <taglib/popularimeterframe.h>
#include <taglib/textidentificationframe.h>
#include <taglib/wavfile.h>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

TagLib::ID3v2::Tag *id3Of(TagLib::File *file)
{
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file))
        return mpeg->ID3v2Tag(true);
    if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file))
        return wav->ID3v2Tag();
    return nullptr;
}

// "DESC=TEXT" for every TXXX frame whose description, upper-cased, is RATING or LOVE RATING.
QStringList texts(const QString &path)
{
    QStringList out;
    std::unique_ptr<TagLib::File> file;
    if (path.endsWith(QLatin1String(".wav")))
        file = std::make_unique<TagLib::RIFF::WAV::File>(QFile::encodeName(path).constData(), false);
    else
        file = std::make_unique<TagLib::MPEG::File>(QFile::encodeName(path).constData(), false);
    TagLib::ID3v2::Tag *tag = id3Of(file.get());
    if (!tag)
        return out;
    const TagLib::ID3v2::FrameList users = tag->frameList("TXXX"); // a copy
    for (TagLib::ID3v2::Frame *frame : users) {
        auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
        if (!user)
            continue;
        const TagLib::String desc = user->description().upper();
        if (desc == "RATING" || desc == "LOVE RATING")
            out << QString::fromStdString(user->description().to8Bit(true)) + u'='
                    + QString::fromStdString(user->fieldList().back().to8Bit(true));
    }
    out.sort();
    return out;
}

void addText(TagLib::ID3v2::Tag *tag, const char *desc, const char *text)
{
    auto *user = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
    user->setDescription(desc);
    user->setText(text);
    tag->addFrame(user);
}

// basic.mp3 with no POPM and no TXXX:RATING, then the given text frames, and an APEv2 tag
// when `ape`.
bool makeMp3(const QString &path, const QList<QPair<const char *, const char *>> &frames, bool ape)
{
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
    tag->removeFrames("POPM");
    const TagLib::ID3v2::FrameList users = tag->frameList("TXXX"); // a copy
    for (TagLib::ID3v2::Frame *frame : users) {
        auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
        if (user && user->description().upper().find("RATING") != -1)
            tag->removeFrame(frame);
    }
    for (const auto &frame : frames)
        addText(tag, frame.first, frame.second);
    int kinds = TagLib::MPEG::File::ID3v2;
    if (ape) {
        file.APETag(true)->setComment("ape c");
        kinds |= TagLib::MPEG::File::APE;
    }
    return file.save(kinds, TagLib::File::StripNone, TagLib::ID3v2::v4);
}

}

class TagWriteRatingTxxxMoreTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void undoGivesBackTheTextWhereItCannotBeKeptByName_data();
    void undoGivesBackTheTextWhereItCannotBeKeptByName();
    void aWavWithAnInfoChunkGetsItsTextBack();
    void aTextThatIsNotARatingStays();
    void aLowerCaseDescriptionIsTakenOut();
    void twoTextFramesBothGoAndComeBack();
    void loveRatingStaysBesideAClear();
    void aSetOtherTxxxKeyIsStillTaken();

private:
    QString copy(const char *fixture);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagWriteRatingTxxxMoreTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteRatingTxxxMoreTest::copy(const char *fixture)
{
    const QString target = m_work + QLatin1Char('/') + QLatin1String(fixture);
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagWriteRatingTxxxMoreTest::undoGivesBackTheTextWhereItCannotBeKeptByName_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("MP3 + APEv2, a clear") << QStringLiteral("clear");
    QTest::newRow("MP3 + APEv2, a set") << QStringLiteral("set");
    QTest::newRow("MP3 + APEv2, Remove Tags (All tags)") << QStringLiteral("remove");
}

void TagWriteRatingTxxxMoreTest::undoGivesBackTheTextWhereItCannotBeKeptByName()
{
    // Rule (a): where the entries cannot be kept by name, the RATING text is kept by its values.
    QFETCH(QString, how);
    const QString path = copy("basic.mp3");
    QVERIFY(makeMp3(path, { { "RATING", "80" } }, true));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });

    TagChanges change;
    if (how == QLatin1String("clear")) {
        change.fields.insert(QStringLiteral("Rating"), QStringList());
    } else if (how == QLatin1String("set")) {
        change.fields.insert(QStringLiteral("Rating"), { QStringLiteral("3") });
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    }
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(texts(path), QStringList());
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(texts(path), QStringList { QStringLiteral("RATING=80") });
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
}

void TagWriteRatingTxxxMoreTest::aWavWithAnInfoChunkGetsItsTextBack()
{
    const QString path = copy("basic.wav");
    {
        TagLib::RIFF::WAV::File file(QFile::encodeName(path).constData(), false);
        TagLib::ID3v2::Tag *tag = file.ID3v2Tag();
        tag->removeFrames("POPM");
        addText(tag, "RATING", "80");
        file.InfoTag()->setTitle("info title");
        QVERIFY(file.save(TagLib::RIFF::WAV::File::AllTags, TagLib::File::StripNone, TagLib::ID3v2::v4));
    }
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a clear"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(texts(path), QStringList { QStringLiteral("RATING=80") });
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
}

void TagWriteRatingTxxxMoreTest::aTextThatIsNotARatingStays()
{
    // Item 3: a RATING text that does not read as a number is not the Rating (R-RATING): the
    // reader shows it in other, and a set of the Rating leaves it.
    const QString path = copy("basic.mp3");
    QVERIFY(makeMp3(path, { { "RATING", "abc" } }, false));
    QCOMPARE(tagsOf(path).other.value(QStringLiteral("RATING")), QStringList { QStringLiteral("abc") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), { QStringLiteral("3") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    const TrackTags now = tagsOf(path);
    QCOMPARE(now.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("3") });
    QCOMPARE(now.other.value(QStringLiteral("RATING")), QStringList { QStringLiteral("abc") });
    QCOMPARE(texts(path), QStringList { QStringLiteral("RATING=abc") });
}

void TagWriteRatingTxxxMoreTest::aLowerCaseDescriptionIsTakenOut()
{
    const QString path = copy("basic.mp3");
    QVERIFY(makeMp3(path, { { "rating", "80" } }, false));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(texts(path), QStringList());
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
}

void TagWriteRatingTxxxMoreTest::twoTextFramesBothGoAndComeBack()
{
    const QString path = copy("basic.mp3");
    QVERIFY(makeMp3(path, { { "RATING", "80" }, { "Rating", "60" } }, false));
    QCOMPARE(texts(path), QStringList({ QStringLiteral("RATING=80"), QStringLiteral("Rating=60") }));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a clear"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(texts(path), QStringList());
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(texts(path), QStringList({ QStringLiteral("RATING=80"), QStringLiteral("Rating=60") }));
}

void TagWriteRatingTxxxMoreTest::loveRatingStaysBesideAClear()
{
    const QString path = copy("basic.mp3");
    QVERIFY(makeMp3(path, { { "RATING", "80" }, { "LOVE RATING", "L" } }, false));
    const QStringList love = tagsOf(path).fields.value(QStringLiteral("Love"));
    QCOMPARE(love, QStringList { QStringLiteral("L") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(texts(path), QStringList { QStringLiteral("LOVE RATING=L") });
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Love")), love);
}

void TagWriteRatingTxxxMoreTest::aSetOtherTxxxKeyIsStillTaken()
{
    // Only a removal written TXXX:NAME is refused; a value is not (unchanged by 2g).
    const QString path = copy("basic.mp3");
    TagChanges change;
    change.other.insert(QStringLiteral("TXXX:FOO"), { QStringLiteral("v") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
}

QTEST_MAIN(TagWriteRatingTxxxMoreTest)
#include "tst_tagwrite_rating_txxx_more.moc"
