// LOCKED ACCEPTANCE TEST (2g-tags: a plain change never takes out a key a field is read from unless
// the reader shows it as an other key; a key an MPEG-4 file cannot hold is refused with its name;
// rows the reviews found missing). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-INVALID, W-FREEFORM-ANY, W-RAW), tag-undo.md
// (UN-RAW 1). The review of fix-81, needs-planner 2: `--clear-other TITLE` alone said `unchanged`
// and wrote nothing, and beside any other change took the Title out and said `saved`; the same
// for a field's home key in every format. Its X2 and X4 had no row. Its item 4: `~A:B` on an
// MPEG-4 file failed with only `could not save`. The review of UNDO-WHOLE-b round 2, item 2 (M6):
// no row caught the group drop applied to every field. The review of M4A-RAW round 2, O3: no row
// held that a refused save leaves no `.lbsave-` copy. Each row works on a copy of a fixture.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <taglib/commentsframe.h>
#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/textidentificationframe.h>
#include <taglib/unsynchronizedlyricsframe.h>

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

// Every ID3v2 frame of the file, by the tag library: "ID", "TXXX:DESC", "COMM:DESC:LANG",
// "USLT:DESC:LANG", each with "=" and its text.
QStringList id3Frames(const QString &path)
{
    QStringList out;
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    if (!file.isValid() || !file.hasID3v2Tag())
        return out;
    const auto text = [](const TagLib::String &s) { return QString::fromStdString(s.to8Bit(true)); };
    for (TagLib::ID3v2::Frame *frame : file.ID3v2Tag()->frameList()) {
        const QString id = QString::fromLatin1(frame->frameID().data(), 4);
        if (auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame)) {
            out << QStringLiteral("TXXX:") + text(user->description()) + u'='
                    + text(user->fieldList().back());
        } else if (auto *comment = dynamic_cast<TagLib::ID3v2::CommentsFrame *>(frame)) {
            out << QStringLiteral("COMM:") + text(comment->description()) + u':'
                    + QString::fromLatin1(comment->language().data(), 3) + u'=' + text(comment->text());
        } else if (auto *lyrics = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame *>(frame)) {
            out << QStringLiteral("USLT:") + text(lyrics->description()) + u':'
                    + QString::fromLatin1(lyrics->language().data(), 3) + u'=' + text(lyrics->text());
        } else if (auto *plain = dynamic_cast<TagLib::ID3v2::TextIdentificationFrame *>(frame)) {
            out << id + u'=' + text(plain->toString());
        }
    }
    out.sort();
    return out;
}

const QString kHomeWords = QStringLiteral(": this key is where a field is read from; change the field instead");

}

class TagWriteKeysRefusedTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void takingOutAFieldsHomeKeyIsRefused_data();
    void takingOutAFieldsHomeKeyIsRefused();
    void takingOutAFieldsHomeKeyBesideAnotherChangeIsRefused_data();
    void takingOutAFieldsHomeKeyBesideAnotherChangeIsRefused();
    void aSecondNameShownAsOtherIsStillTakenOut();
    void aBlankValueTakesOutASecondName();
    void workIsNotGivenAValueByAPlainChange();
    void aKeyAnMpeg4FileCannotHoldIsRefusedByName();
    void aRefusedSaveLeavesNoCopy();
    void theGroupDropTouchesOnlyItsField();

private:
    QString copy(const char *fixture);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagWriteKeysRefusedTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteKeysRefusedTest::copy(const char *fixture)
{
    const QString target = m_work + QLatin1Char('/') + QLatin1String(fixture);
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// ---- W-INVALID: a field's home key -----------------------------------------------------------

void TagWriteKeysRefusedTest::takingOutAFieldsHomeKeyIsRefused_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("key");
    QTest::newRow("mp3 TITLE") << QStringLiteral("basic.mp3") << QStringLiteral("TITLE");
    QTest::newRow("mp3 WORK (Grouping's home in ID3v2)") << QStringLiteral("basic.mp3")
                                                         << QStringLiteral("WORK");
    QTest::newRow("mp3 title (any case)") << QStringLiteral("basic.mp3") << QStringLiteral("title");
    QTest::newRow("m4a TITLE") << QStringLiteral("basic.m4a") << QStringLiteral("TITLE");
    QTest::newRow("flac DATE") << QStringLiteral("basic.flac") << QStringLiteral("DATE");
    QTest::newRow("flac TRACKTOTAL") << QStringLiteral("twohomes.flac")
                                     << QStringLiteral("TRACKTOTAL");
}

void TagWriteKeysRefusedTest::takingOutAFieldsHomeKeyIsRefused()
{
    QFETCH(QString, fixture);
    QFETCH(QString, key);
    const QString path = copy(fixture.toUtf8().constData());
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.other.insert(key, QStringList());
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems, QStringList({ key + kHomeWords }));
    QVERIFY(bytesOf(path) == before);
}

void TagWriteKeysRefusedTest::takingOutAFieldsHomeKeyBesideAnotherChangeIsRefused_data()
{
    takingOutAFieldsHomeKeyIsRefused_data();
}

void TagWriteKeysRefusedTest::takingOutAFieldsHomeKeyBesideAnotherChangeIsRefused()
{
    // The review's case: beside another change the field was taken out and `saved` said.
    QFETCH(QString, fixture);
    QFETCH(QString, key);
    const QString path = copy(fixture.toUtf8().constData());
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.fields.insert(QStringLiteral("Comment"), { QStringLiteral("beside") });
    change.other.insert(key, QStringList());
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems, QStringList({ key + kHomeWords }));
    QVERIFY(bytesOf(path) == before);
}

void TagWriteKeysRefusedTest::aSecondNameShownAsOtherIsStillTakenOut()
{
    // Control: WORK in an MPEG-4 file is a second name the reader shows; fix-81 takes it out.
    const QString path = copy("twohomes.m4a");
    QVERIFY(tagsOf(path).other.contains(QStringLiteral("WORK")));
    TagChanges change;
    change.other.insert(QStringLiteral("WORK"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QVERIFY(!tagsOf(path).other.contains(QStringLiteral("WORK")));
}

void TagWriteKeysRefusedTest::aBlankValueTakesOutASecondName()
{
    // X2: a blank value is a removal (W-FIELDS), also for a second name.
    const QString path = copy("twohomes.mp3");
    const TrackTags was = tagsOf(path);
    QVERIFY(was.other.contains(QStringLiteral("PUBLISHER")));
    const QStringList publisher = was.fields.value(QStringLiteral("Publisher"));
    QVERIFY(!publisher.isEmpty());
    TagChanges change;
    change.other.insert(QStringLiteral("PUBLISHER"), { QString() });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    const TrackTags now = tagsOf(path);
    QVERIFY(!now.other.contains(QStringLiteral("PUBLISHER")));
    QCOMPARE(now.fields.value(QStringLiteral("Publisher")), publisher);
}

void TagWriteKeysRefusedTest::workIsNotGivenAValueByAPlainChange()
{
    // X4: WORK, shown as an other key in an MPEG-4 file, is not given a value by a plain change.
    const QString path = copy("twohomes.m4a");
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.other.insert(QStringLiteral("WORK"), { QStringLiteral("a new work") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::InvalidChange));
    QVERIFY(bytesOf(path) == before);
}

// ---- W-FREEFORM-ANY: the words -----------------------------------------------------------------

void TagWriteKeysRefusedTest::aKeyAnMpeg4FileCannotHoldIsRefusedByName()
{
    const QString path = copy("basic.m4a");
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.other.insert(QStringLiteral("~A:B"), { QStringLiteral("x") });
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems,
        QStringList({ QStringLiteral("~A:B: an MPEG-4 file cannot hold this key") }));
    QVERIFY(bytesOf(path) == before);
}

// ---- W-RAW: a refused save makes nothing ---------------------------------------------------------

void TagWriteKeysRefusedTest::aRefusedSaveLeavesNoCopy()
{
    const QString path = copy("rawfree_names.m4a");
    TagChanges change;
    change.other.insert(QStringLiteral("LATIN"), { QStringLiteral("new") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::InvalidChange));
    const QStringList left = QDir(m_work).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
        | QDir::NoDotAndDotDot);
    QCOMPARE(left, QStringList({ QStringLiteral("rawfree_names.m4a") }));
}

// ---- UN-RAW 1: the group drop is the field's own --------------------------------------------------

void TagWriteKeysRefusedTest::theGroupDropTouchesOnlyItsField()
{
    // M6: a Grouping held by an iTunes GRP1 frame alone cannot be kept by name, so Grouping comes
    // back by values. The other frames of the file still come back by name.
    const QString path = copy("basic.mp3");
    {
        TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
        TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
        tag->removeFrames("TIT1");
        tag->removeFrames("GRP1");
        auto *grouping = new TagLib::ID3v2::TextIdentificationFrame("GRP1", TagLib::String::UTF8);
        grouping->setText(TagLib::String("My Grouping", TagLib::String::UTF8));
        tag->addFrame(grouping);
        auto *note = new TagLib::ID3v2::CommentsFrame(TagLib::String::UTF8);
        note->setLanguage(TagLib::ByteVector("deu", 3));
        note->setDescription(TagLib::String("Liner", TagLib::String::UTF8));
        note->setText(TagLib::String("Notiz", TagLib::String::UTF8));
        tag->addFrame(note);
        auto *verse = new TagLib::ID3v2::UnsynchronizedLyricsFrame(TagLib::String::UTF8);
        verse->setLanguage(TagLib::ByteVector("deu", 3));
        verse->setDescription(TagLib::String("Strophe", TagLib::String::UTF8));
        verse->setText(TagLib::String("Hallo Welt", TagLib::String::UTF8));
        tag->addFrame(verse);
        QVERIFY(file.save(TagLib::MPEG::File::ID3v2, TagLib::File::StripNone, TagLib::ID3v2::v4));
    }
    const QStringList frames = id3Frames(path);
    QVERIFY2(frames.contains(QStringLiteral("COMM:Liner:deu=Notiz")), qPrintable(frames.join(u'|')));
    QVERIFY2(frames.contains(QStringLiteral("USLT:Strophe:deu=Hallo Welt")), qPrintable(frames.join(u'|')));
    QVERIFY2(frames.contains(QStringLiteral("TXXX:MOOD=Sad")), qPrintable(frames.join(u'|')));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    RemoveOptions all;
    all.allTags = true;
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(path, removeTags(tagsOf(path), all)).status), int(WriteResult::Status::Ok));
    undo.end();
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });

    const QStringList after = id3Frames(path);
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Grouping")),
        QStringList { QStringLiteral("My Grouping") });
    for (const QString &frame : { QStringLiteral("COMM:Liner:deu=Notiz"),
             QStringLiteral("USLT:Strophe:deu=Hallo Welt"), QStringLiteral("TXXX:MOOD=Sad") })
        QVERIFY2(after.contains(frame), qPrintable(frame + QStringLiteral(" | ") + after.join(u'|')));
}

QTEST_MAIN(TagWriteKeysRefusedTest)
#include "tst_tagwrite_keys_refused.moc"
