// LOCKED ACCEPTANCE TEST (2g-rating: the RATING text key is Rating's home, so a plain change takes
// it out only where the reader shows it as an other key; two keys an MPEG-4 file cannot hold are
// both named). Written by the planner, not the builder. The builder makes these pass by changing
// src/, never by editing this file. A test believed to be wrong is reported, with the reason, and
// left alone.
//
// Expected values: docs/spec/tag-writing.md (W-INVALID, W-FREEFORM-ANY, W-RATING), tag-reading.md
// (R-RATING). The review of 2g-tags, item 1: Rating has no keys in the field table, but is read
// from the RATING text key, so `--set Comment=rv --clear-other RATING` said `saved` and took the
// Rating out. Its item 2 (B8): no row held two unholdable keys together. Each row works on a copy
// of a fixture.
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

const QString kHomeWords = QStringLiteral(": this key is where a field is read from; change the field instead");

// An MP3 whose Rating is held by a TXXX:RATING frame alone (no POPM), or by a POPM frame with a
// losing TXXX:RATING beside it.
bool giveMp3TextRating(const QString &path, bool withPopm)
{
    TagLib::MPEG::File file(QFile::encodeName(path).constData(), false);
    TagLib::ID3v2::Tag *tag = file.ID3v2Tag(true);
    tag->removeFrames("POPM");
    for (TagLib::ID3v2::Frame *frame : tag->frameList("TXXX")) {
        auto *user = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
        if (user && user->description().upper() == "RATING")
            tag->removeFrame(frame);
    }
    auto *text = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
    text->setDescription("RATING");
    text->setText("80");
    tag->addFrame(text);
    if (withPopm) {
        auto *popm = new TagLib::ID3v2::PopularimeterFrame();
        popm->setEmail("a@example.invalid");
        popm->setRating(255);
        tag->addFrame(popm);
    }
    return file.save(TagLib::MPEG::File::ID3v2, TagLib::File::StripNone, TagLib::ID3v2::v4);
}

}

class TagWriteRatingHomeTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void takingOutRatingsHomeIsRefused_data();
    void takingOutRatingsHomeIsRefused();
    void aLosingRatingTextShownAsOtherIsStillTakenOut();
    void twoKeysAnMpeg4FileCannotHoldAreBothNamed();

private:
    QString copy(const QString &fixture);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void TagWriteRatingHomeTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteRatingHomeTest::copy(const QString &fixture)
{
    const QString target = m_work + QLatin1Char('/') + fixture;
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + fixture, target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagWriteRatingHomeTest::takingOutRatingsHomeIsRefused_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("key");
    QTest::addColumn<bool>("beside");
    struct Row {
        const char *name;
        const char *fixture;
        const char *key;
    };
    const Row rows[] = {
        { "flac", "basic.flac", "RATING" },
        { "opus", "basic.opus", "RATING" },
        { "wv", "basic.wv", "RATING" },
        { "m4a", "basic.m4a", "RATING" },
        { "mp3 TXXX:RATING, no POPM", "basic.mp3", "RATING" },
        { "flac rating (any case)", "basic.flac", "rating" },
    };
    for (const Row &row : rows) {
        QTest::newRow((QByteArray(row.name) + ", alone").constData())
            << QString::fromLatin1(row.fixture) << QString::fromLatin1(row.key) << false;
        QTest::newRow((QByteArray(row.name) + ", beside a change").constData())
            << QString::fromLatin1(row.fixture) << QString::fromLatin1(row.key) << true;
    }
}

void TagWriteRatingHomeTest::takingOutRatingsHomeIsRefused()
{
    QFETCH(QString, fixture);
    QFETCH(QString, key);
    QFETCH(bool, beside);
    const QString path = copy(fixture);
    if (fixture.endsWith(QLatin1String(".mp3"))) {
        QVERIFY(giveMp3TextRating(path, false));
    } else {
        TagChanges stars;
        stars.fields.insert(QStringLiteral("Rating"), { QStringLiteral("4") });
        // basic.flac holds four stars already: either answer leaves RATING holding them.
        const WriteResult::Status given = writeTags(path, stars).status;
        QVERIFY(given == WriteResult::Status::Ok || given == WriteResult::Status::Unchanged);
    }
    const TrackTags was = tagsOf(path);
    QCOMPARE(was.fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
    QVERIFY(!was.other.contains(QStringLiteral("RATING")));

    const QByteArray before = bytesOf(path);
    TagChanges change;
    if (beside)
        change.fields.insert(QStringLiteral("Comment"), { QStringLiteral("rv") });
    change.other.insert(key, QStringList());
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems, QStringList({ key + kHomeWords }));
    QVERIFY(bytesOf(path) == before);
    QCOMPARE(tagsOf(path).fields.value(QStringLiteral("Rating")), QStringList { QStringLiteral("4") });
}

void TagWriteRatingHomeTest::aLosingRatingTextShownAsOtherIsStillTakenOut()
{
    // Control: beside a POPM the RATING text loses (R-RATING) and the reader shows it in other;
    // taking it out is allowed and leaves the POPM's Rating.
    const QString path = copy(QStringLiteral("basic.mp3"));
    QVERIFY(giveMp3TextRating(path, true));
    const TrackTags was = tagsOf(path);
    QCOMPARE(was.other.value(QStringLiteral("RATING")), QStringList { QStringLiteral("80") });
    const QStringList stars = was.fields.value(QStringLiteral("Rating"));
    QCOMPARE(stars, QStringList { QStringLiteral("5") });
    TagChanges change;
    change.other.insert(QStringLiteral("RATING"), QStringList());
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    const TrackTags now = tagsOf(path);
    QVERIFY(!now.other.contains(QStringLiteral("RATING")));
    QCOMPARE(now.fields.value(QStringLiteral("Rating")), stars);
}

void TagWriteRatingHomeTest::twoKeysAnMpeg4FileCannotHoldAreBothNamed()
{
    // B8: both keys are named, each once, as given.
    const QString path = copy(QStringLiteral("basic.m4a"));
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.other.insert(QStringLiteral("~A:B"), { QStringLiteral("x") });
    change.other.insert(QStringLiteral("~c:d"), { QStringLiteral("y") });
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QStringList problems = wrote.problems;
    problems.sort();
    QCOMPARE(problems,
        QStringList({ QStringLiteral("~A:B: an MPEG-4 file cannot hold this key"),
            QStringLiteral("~c:d: an MPEG-4 file cannot hold this key") }));
    QVERIFY(bytesOf(path) == before);
}

QTEST_MAIN(TagWriteRatingHomeTest)
#include "tst_tagwrite_rating_home.moc"
