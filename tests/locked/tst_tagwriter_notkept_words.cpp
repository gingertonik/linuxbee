// LOCKED ACCEPTANCE TEST (2g-window: the "not kept" words for a value given twice). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-ID3VER, "Not kept"). The review of 2g-tags, item 3:
// a v2.3 save of Year 2007 given twice said `Year: 2007; 2007 became 2007`. Works on copies of
// basic.mp3 in a folder of its own.
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"

using namespace linuxbee;

class TagWriterNotKeptWordsTest : public QObject {
    Q_OBJECT
private slots:
    void aRepeatedValueIsSaidOnce();

private:
    QString copy();
    QTemporaryDir m_dir;
    int m_counter = 0;
};

QString TagWriterNotKeptWordsTest::copy()
{
    const QString path = m_dir.filePath(QStringLiteral("f%1.mp3").arg(++m_counter));
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path))
        QTest::qFail("could not copy the fixture", __FILE__, __LINE__);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    return path;
}

void TagWriterNotKeptWordsTest::aRepeatedValueIsSaidOnce()
{
    QVERIFY(m_dir.isValid());
    WriteOptions v23;
    v23.id3Version = WriteOptions::Id3Version::V23;
    // Year given twice: ID3v2.3 holds it once. The value is kept; the repeat is not.
    TagChanges twice;
    twice.fields.insert(QStringLiteral("Year"), { QStringLiteral("2007"), QStringLiteral("2007") });
    const WriteResult wrote = writeTags(copy(), twice, v23);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QCOMPARE(wrote.notKept, QStringList { QStringLiteral("Year: a repeated value is not kept (2007)") });
    // A value that did change is said as before.
    TagChanges changed;
    changed.fields.insert(QStringLiteral("Year"), { QStringLiteral("2019-03") });
    QCOMPARE(writeTags(copy(), changed, v23).notKept,
        QStringList { QStringLiteral("Year: 2019-03 became 2019") });
}

QTEST_MAIN(TagWriterNotKeptWordsTest)
#include "tst_tagwriter_notkept_words.moc"
