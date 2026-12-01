// LOCKED ACCEPTANCE TEST (a change whose item would land on a hidden raw MPEG-4 item's exact name is
// refused with words; taking a key out leaves the item; fix-m4a-raw). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-RAW). The review of fix-m4a-raw-freeform,
// needs-planner 1 and 2: the tag library holds one item per name, so a change written under the
// exact name of a raw item (one marked as text whose bytes are not text, which is not shown)
// replaced it, and the user, who cannot see it, could not know. The planner's ruling: such a
// change is refused for the file, nothing of it written, with the line `a hidden item named NAME
// would be replaced`. The fixture rawfree_names.m4a is made by
// tests/data/tags/make_rawfree_names.py (mutagen) and committed: raw items LATIN and LABEL (the
// name the Publisher field is written under). Every case works on copies.
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"

using linuxbee::TagChanges;
using linuxbee::WriteResult;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly))
        return { };
    return in.readAll();
}

linuxbee::TrackTags tagsOf(const QString &path)
{
    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    return linuxbee::readTags(path, options).tags;
}

}

class TagWriteMp4RawFreeNamesTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void theFixtureHidesBoth();
    void aKeyOnARawItemsNameIsRefused();
    void aKeyInSmallLettersIsRefusedToo();
    void aFieldWrittenUnderARawItemsNameIsRefused();
    void takingTheKeyOutLeavesTheItem();
    void aSaveOfAnotherFieldGoesThrough();

private:
    QString copy();
    QTemporaryDir m_dir;
    int m_counter = 0;
    QString m_work;
};

void TagWriteMp4RawFreeNamesTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteMp4RawFreeNamesTest::copy()
{
    const QString target = m_work + QStringLiteral("/rawfree_names.m4a");
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/rawfree_names.m4a"), target))
        QTest::qFail("could not copy the fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// The rig: neither raw item is shown (R-RAW); each is in the file once.
void TagWriteMp4RawFreeNamesTest::theFixtureHidesBoth()
{
    const QString file = copy();
    const auto tags = tagsOf(file);
    QVERIFY(!tags.other.contains(QStringLiteral("LATIN")));
    QVERIFY(tags.fields.value(QStringLiteral("Publisher")).isEmpty());
    const QByteArray bytes = bytesOf(file);
    QCOMPARE(bytes.count(QByteArray("caf\xe9", 4)), 1);
    QCOMPARE(bytes.count(QByteArray("Hidd\xe9n", 6)), 1);
}

void TagWriteMp4RawFreeNamesTest::aKeyOnARawItemsNameIsRefused()
{
    const QString file = copy();
    const QByteArray before = bytesOf(file);
    TagChanges change;
    change.other.insert(QStringLiteral("LATIN"), { QStringLiteral("new") });
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::InvalidChange, qPrintable(wrote.problems.join(u'|')));
    QCOMPARE(wrote.problems, QStringList({ QStringLiteral("a hidden item named LATIN would be replaced") }));
    QCOMPARE(bytesOf(file), before);
}

void TagWriteMp4RawFreeNamesTest::aKeyInSmallLettersIsRefusedToo()
{
    // The tag library writes the key under its own name, LATIN.
    const QString file = copy();
    const QByteArray before = bytesOf(file);
    TagChanges change;
    change.other.insert(QStringLiteral("latin"), { QStringLiteral("new") });
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::InvalidChange, qPrintable(wrote.problems.join(u'|')));
    QCOMPARE(wrote.problems, QStringList({ QStringLiteral("a hidden item named LATIN would be replaced") }));
    QCOMPARE(bytesOf(file), before);
}

void TagWriteMp4RawFreeNamesTest::aFieldWrittenUnderARawItemsNameIsRefused()
{
    const QString file = copy();
    const QByteArray before = bytesOf(file);
    TagChanges change;
    change.fields.insert(QStringLiteral("Publisher"), { QStringLiteral("New Label") });
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::InvalidChange, qPrintable(wrote.problems.join(u'|')));
    QCOMPARE(wrote.problems, QStringList({ QStringLiteral("a hidden item named LABEL would be replaced") }));
    QCOMPARE(bytesOf(file), before);
}

void TagWriteMp4RawFreeNamesTest::takingTheKeyOutLeavesTheItem()
{
    // Nothing shown changes, so nothing is written; the hidden item stays.
    const QString file = copy();
    const QByteArray before = bytesOf(file);
    TagChanges change;
    change.other.insert(QStringLiteral("LATIN"), QStringList());
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Unchanged, qPrintable(wrote.problems.join(u'|')));
    QCOMPARE(bytesOf(file), before);
}

void TagWriteMp4RawFreeNamesTest::aSaveOfAnotherFieldGoesThrough()
{
    const QString file = copy();
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("Saved") });
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    const QByteArray bytes = bytesOf(file);
    QCOMPARE(bytes.count(QByteArray("caf\xe9", 4)), 1);
    QCOMPARE(bytes.count(QByteArray("Hidd\xe9n", 6)), 1);
    QCOMPARE(tagsOf(file).fields.value(QStringLiteral("Title")), QStringList({ QStringLiteral("Saved") }));
}

QTEST_GUILESS_MAIN(TagWriteMp4RawFreeNamesTest)
#include "tst_tagwrite_mp4_rawfree_names.moc"
