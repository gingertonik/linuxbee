// LOCKED ACCEPTANCE TEST (MPEG-4 freeform items that are not text: the whole item is kept). Written
// by the reviewer, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md, W-RAW: after any save such an item is in the file as it
// was, "its name space, its name, its data type and its bytes, once", and Remove Tags with "All
// tags" leaves it. The review of fix-m4a-raw-freeform (2026-12-01) found that a save of the Title
// alone dropped every data atom of such an item that is not marked as text (main kept them) and
// wrote its locale as 0, and that Remove Tags, an edit of a field, or an edit of an other key took
// such an item out when a shown item had its name in other letters.
//
// The test reads the file's bytes itself: each item is pinned whole, the `----` atom's own size and
// name included, so a data atom added or dropped is seen. The fixture rawfree_whole.m4a is made by
// tests/data/tags/make_rawfree_whole.py (mutagen) and committed. Every case works on copies.
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"

using linuxbee::RemoveOptions;
using linuxbee::TagChanges;
using linuxbee::WriteResult;

namespace {

QByteArray be32(int value)
{
    QByteArray out(4, '\0');
    out[0] = char((value >> 24) & 0xFF);
    out[1] = char((value >> 16) & 0xFF);
    out[2] = char((value >> 8) & 0xFF);
    out[3] = char(value & 0xFF);
    return out;
}

QByteArray atom(const char *name, const QByteArray &payload)
{
    return be32(8 + int(payload.size())) + QByteArray(name, 4) + payload;
}

struct Data {
    int type;
    QByteArray locale;
    QByteArray bytes;
};

// The whole `----` atom of an item in Apple's name space, as the file holds it.
QByteArray item(const QByteArray &name, const QList<Data> &data)
{
    QByteArray inner = atom("mean", QByteArray(4, '\0') + QByteArray("com.apple.iTunes"));
    inner += atom("name", QByteArray(4, '\0') + name);
    for (const Data &one : data)
        inner += atom("data", be32(one.type) + one.locale + one.bytes);
    return atom("----", inner);
}

const QByteArray kNoLocale(4, '\0');

struct Raw {
    const char *label;
    QByteArray bytes;
};

// The raw items of the fixture, whole.
QList<Raw> raws()
{
    return {
        { "MULTI (four data atoms, one binary)",
            item("MULTI",
                { { 1, kNoLocale, QByteArray("ok text") }, { 1, kNoLocale, QByteArray("caf\xe9", 4) },
                    { 0, kNoLocale, QByteArray("\x01\x02\x03", 3) },
                    { 1, kNoLocale, QByteArray("second ok") } }) },
        { "MULTI0 (a binary data atom first)",
            item("MULTI0",
                { { 0, kNoLocale, QByteArray("\x09\x08", 2) },
                    { 1, kNoLocale, QByteArray("na\xefve", 5) } }) },
        { "LOC (locale enUS)", item("LOC", { { 1, QByteArray("enUS"), QByteArray("loc\xe9", 4) } }) },
        { "RAWONLY (beside rawonly)", item("RAWONLY", { { 1, kNoLocale, QByteArray("only\xe9", 5) } }) },
        { "PUBLISHER (beside publisher)",
            item("PUBLISHER", { { 1, kNoLocale, QByteArray("Hidd\xe9n", 6) } }) },
    };
}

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

} // namespace

class TagWriteMp4RawFreeWholeTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void theFixtureHoldsTheItemsWhole();
    void theShownItemsAreShown();
    void aSaveKeepsTheWholeItem_data();
    void aSaveKeepsTheWholeItem();

private:
    QString copy();
    QTemporaryDir m_dir;
    int m_counter = 0;
    QString m_work;
};

void TagWriteMp4RawFreeWholeTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteMp4RawFreeWholeTest::copy()
{
    const QString target = m_work + QStringLiteral("/rawfree_whole.m4a");
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/rawfree_whole.m4a"), target))
        QTest::qFail("could not copy the fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// The rig: each raw item is in the fixture once, whole. If this fails, the rows after it test
// nothing.
void TagWriteMp4RawFreeWholeTest::theFixtureHoldsTheItemsWhole()
{
    const QByteArray file = bytesOf(copy());
    QVERIFY(!file.isEmpty());
    for (const Raw &raw : raws())
        QVERIFY2(file.count(raw.bytes) == 1, raw.label);
}

// The rig: the text items beside the raw ones are shown (R-RAW hides only the raw ones).
void TagWriteMp4RawFreeWholeTest::theShownItemsAreShown()
{
    const auto tags = tagsOf(copy());
    QCOMPARE(tags.other.value(QStringLiteral("RAWONLY")), QStringList({ QStringLiteral("shown other") }));
    QCOMPARE(tags.fields.value(QStringLiteral("Publisher")),
        QStringList({ QStringLiteral("Shown Label") }));
    for (const char *key : { "MULTI", "MULTI0", "LOC" })
        QVERIFY2(!tags.other.contains(QLatin1String(key)), key);
}

// W-RAW: after any save each raw item is in the file as it was, whole and once, whatever the save
// named; and the save did what it was asked.
void TagWriteMp4RawFreeWholeTest::aSaveKeepsTheWholeItem_data()
{
    QTest::addColumn<QString>("what");
    QTest::newRow("Title") << QStringLiteral("title");
    QTest::newRow("Remove Tags, all tags") << QStringLiteral("removeAll");
    QTest::newRow("Publisher, shown beside PUBLISHER") << QStringLiteral("publisher");
    QTest::newRow("the other key RAWONLY, shown beside RAWONLY") << QStringLiteral("rawonly");
    QTest::newRow("the other key RAWONLY taken out") << QStringLiteral("rawonlyOut");
}

void TagWriteMp4RawFreeWholeTest::aSaveKeepsTheWholeItem()
{
    QFETCH(QString, what);
    const QString file = copy();
    TagChanges change;
    if (what == QLatin1String("title")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("Saved") });
    } else if (what == QLatin1String("publisher")) {
        change.fields.insert(QStringLiteral("Publisher"), { QStringLiteral("New Label") });
    } else if (what == QLatin1String("rawonly")) {
        change.other.insert(QStringLiteral("RAWONLY"), { QStringLiteral("edited") });
    } else if (what == QLatin1String("rawonlyOut")) {
        change.other.insert(QStringLiteral("RAWONLY"), QStringList());
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = linuxbee::removeTags(tagsOf(file), all);
    }
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));

    const QByteArray bytes = bytesOf(file);
    QStringList notAsTheyWere;
    for (const Raw &raw : raws()) {
        if (bytes.count(raw.bytes) != 1)
            notAsTheyWere.append(QLatin1String(raw.label));
    }
    QVERIFY2(notAsTheyWere.isEmpty(), qPrintable(notAsTheyWere.join(QStringLiteral("; "))));

    const auto tags = tagsOf(file);
    if (what == QLatin1String("title"))
        QCOMPARE(tags.fields.value(QStringLiteral("Title")), QStringList({ QStringLiteral("Saved") }));
    if (what == QLatin1String("publisher"))
        QCOMPARE(tags.fields.value(QStringLiteral("Publisher")),
            QStringList({ QStringLiteral("New Label") }));
    if (what == QLatin1String("rawonly"))
        QCOMPARE(tags.other.value(QStringLiteral("RAWONLY")), QStringList({ QStringLiteral("edited") }));
    if (what == QLatin1String("rawonlyOut"))
        QVERIFY2(!tags.other.contains(QStringLiteral("RAWONLY")), "the shown RAWONLY was not taken out");
    if (what == QLatin1String("removeAll")) {
        QVERIFY2(tags.fields.isEmpty(), "Remove Tags left a field");
        QVERIFY2(tags.other.isEmpty(), "Remove Tags left a key it shows");
    }
}

QTEST_GUILESS_MAIN(TagWriteMp4RawFreeWholeTest)
#include "tst_tagwrite_mp4_rawfree_whole.moc"
