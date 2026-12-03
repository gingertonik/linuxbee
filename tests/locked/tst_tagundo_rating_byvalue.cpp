// LOCKED ACCEPTANCE TEST (2g-byvalue: a put-back to a WAV or an MP3 writes the ID3v2 tag from the
// ID3v2 tag alone, so Undo gives back no more than was there; TXXX:RATING kept by values comes back whole). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-WAV, W-RATING), tag-undo.md (UN-RAW, rule (a)). The
// review of 2g-rating-txxx round 2: item 1, a WAV whose ID3 chunk holds only TXXX:RATING beside a
// RIFF INFO chunk gained Title, Artist, Track and Encoder in its ID3 chunk after a Rating clear or
// Remove Tags and Undo, copied from INFO (the planner's row for R5 found the same on an MP3 with
// an APEv2 tag: its comment was copied into a COMM frame); item 4, rows R5 (two values kept by values) and R7 (a
// blank first value). Each row works on a copy of a fixture.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

#include <taglib/apetag.h>
#include <taglib/id3v2tag.h>
#include <taglib/infotag.h>
#include <taglib/mpegfile.h>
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

std::unique_ptr<TagLib::File> open(const QString &path)
{
    const QByteArray name = QFile::encodeName(path);
    if (path.endsWith(QLatin1String(".wav")))
        return std::make_unique<TagLib::RIFF::WAV::File>(name.constData(), false);
    return std::make_unique<TagLib::MPEG::File>(name.constData(), false);
}

TagLib::ID3v2::Tag *id3Of(TagLib::File *file, bool create)
{
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file))
        return create || mpeg->hasID3v2Tag() ? mpeg->ID3v2Tag(create) : nullptr;
    if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file))
        return create || wav->hasID3v2Tag() ? wav->ID3v2Tag() : nullptr;
    return nullptr;
}

// The ID3 chunk's frames: "ID", or "TXXX:DESC=V1|V2" for a TXXX frame. Sorted.
QStringList frames(const QString &path)
{
    QStringList out;
    const std::unique_ptr<TagLib::File> file = open(path);
    TagLib::ID3v2::Tag *tag = id3Of(file.get(), false);
    if (!tag)
        return out;
    for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
        if (auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame)) {
            QStringList values;
            const TagLib::StringList fields = user->fieldList();
            for (unsigned int i = 1; i < fields.size(); ++i)
                values << QString::fromStdString(fields[i].to8Bit(true));
            out << QStringLiteral("TXXX:") + QString::fromStdString(user->description().to8Bit(true))
                    + u'=' + values.join(u'|');
        } else {
            out << QString::fromLatin1(frame->frameID().data(), 4);
        }
    }
    out.sort();
    return out;
}

// The file's ID3 chunk emptied, then one TXXX:RATING frame with these values. A WAV gets an INFO
// chunk with a title and an artist; an MP3 gets an APEv2 tag when `ape`.
bool make(const QString &path, const QStringList &values, bool ape)
{
    const std::unique_ptr<TagLib::File> file = open(path);
    TagLib::ID3v2::Tag *tag = id3Of(file.get(), true);
    // Collected first, into a plain vector: a copied FrameList shares the tag's own list, which
    // deletes its frames when it goes.
    std::vector<TagLib::ID3v2::Frame *> all;
    for (TagLib::ID3v2::Frame *frame : tag->frameList())
        all.push_back(frame);
    for (TagLib::ID3v2::Frame *frame : all)
        tag->removeFrame(frame);
    auto *user = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
    user->setDescription("RATING");
    TagLib::StringList text;
    for (const QString &value : values)
        text.append(TagLib::String(value.toStdString(), TagLib::String::UTF8));
    user->setText(text);
    tag->addFrame(user);
    if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file.get())) {
        wav->InfoTag()->setTitle("info title");
        wav->InfoTag()->setArtist("info artist");
        return wav->save(TagLib::RIFF::WAV::File::AllTags, TagLib::File::StripNone, TagLib::ID3v2::v4);
    }
    auto *mpeg = static_cast<TagLib::MPEG::File *>(file.get());
    int kinds = TagLib::MPEG::File::ID3v2;
    if (ape) {
        mpeg->APETag(true)->setComment("ape c");
        kinds |= TagLib::MPEG::File::APE;
    }
    return mpeg->save(kinds, TagLib::File::StripOthers, TagLib::ID3v2::v4);
}

TagChanges changeFor(const QString &how, const QString &path)
{
    TagChanges change;
    if (how == QLatin1String("clear")) {
        change.fields.insert(QStringLiteral("Rating"), QStringList());
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    }
    return change;
}

}

class TagUndoRatingByValueTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void undoGivesBackNoMoreThanWasThere_data();
    void undoGivesBackNoMoreThanWasThere();
    void twoValuesKeptByValuesComeBack_data();
    void twoValuesKeptByValuesComeBack();
    void aBlankFirstValueStillReadsAsARating();

private:
    QString copy(const char *fixture);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagUndoRatingByValueTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagUndoRatingByValueTest::copy(const char *fixture)
{
    const QString target = m_work + QLatin1Char('/') + QLatin1String(fixture);
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagUndoRatingByValueTest::undoGivesBackNoMoreThanWasThere_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("how");
    QTest::newRow("WAV + INFO, a Rating clear") << QStringLiteral("basic.wav") << QStringLiteral("clear");
    QTest::newRow("WAV + INFO, Remove Tags (All tags)") << QStringLiteral("basic.wav")
                                                        << QStringLiteral("remove");
    QTest::newRow("MP3 + APEv2, a Rating clear") << QStringLiteral("basic.mp3") << QStringLiteral("clear");
    QTest::newRow("MP3 + APEv2, Remove Tags (All tags)") << QStringLiteral("basic.mp3")
                                                         << QStringLiteral("remove");
}

void TagUndoRatingByValueTest::undoGivesBackNoMoreThanWasThere()
{
    // Item 1: the put-back writes the ID3v2 tag from the ID3v2 tag (W-WAV, W-PUTBACK-ID3), not
    // from what the reader shows once it is empty (the INFO chunk's or the APEv2 tag's fields).
    QFETCH(QString, fixture);
    QFETCH(QString, how);
    const QString path = copy(fixture.toUtf8().constData());
    QVERIFY(make(path, { QStringLiteral("80") }, true));
    const QStringList framesBefore = frames(path);
    QCOMPARE(framesBefore.join(u' '), QStringLiteral("TXXX:RATING=80"));
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, changeFor(how, path)).status), int(WriteResult::Status::Ok));
    undo.end();
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(frames(path).join(u' '), framesBefore.join(u' '));
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
}

void TagUndoRatingByValueTest::twoValuesKeptByValuesComeBack_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::newRow("MP3 + APEv2") << QStringLiteral("basic.mp3");
    QTest::newRow("WAV + INFO") << QStringLiteral("basic.wav");
}

void TagUndoRatingByValueTest::twoValuesKeptByValuesComeBack()
{
    // R5: kept by values (rule (a)), a frame of two values comes back with both, in order.
    QFETCH(QString, fixture);
    const QString path = copy(fixture.toUtf8().constData());
    QVERIFY(make(path, { QStringLiteral("80"), QStringLiteral("60") }, true));
    QCOMPARE(frames(path).join(u' '), QStringLiteral("TXXX:RATING=80|60"));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a clear"));
    QCOMPARE(int(undo.write(path, changeFor(QStringLiteral("clear"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(frames(path).join(u' '), QString());
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(frames(path).join(u' '), QStringLiteral("TXXX:RATING=80|60"));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
}

void TagUndoRatingByValueTest::aBlankFirstValueStillReadsAsARating()
{
    // R7: the first value that is not blank is the one read (R-RATING), so the frame is the
    // Rating's, and a clear takes it out.
    const QString path = copy("basic.mp3");
    QVERIFY(make(path, { QString(), QStringLiteral("80") }, false));
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    TagChanges change;
    change.fields.insert(QStringLiteral("Rating"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(frames(path).join(u' '), QString());
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList());
}

QTEST_MAIN(TagUndoRatingByValueTest)
#include "tst_tagundo_rating_byvalue.moc"
