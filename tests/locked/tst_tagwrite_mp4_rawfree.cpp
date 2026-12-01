// LOCKED ACCEPTANCE TEST (MPEG-4 freeform items that are marked as text and are not text). Written
// by the reviewer, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-reading.md (R-RAW) and docs/spec/tag-writing.md (W-RAW). The
// review of fix-undo-a3 (2026-12-01) found the freeform item `Encoding Params`, which iTunes fills
// with bytes that are not text, cut on every save of 6 of 23 corpus M4A files, whatever the save
// changed; with the tag library in use it is emptied outright, and so is any such item whose bytes
// are not UTF-8. The test reads the file's bytes itself and asks the tag library nothing about them.
//
// The fixture rawfree.m4a is made by tests/data/tags/make_rawfree.py (mutagen) and committed. Every
// case works on copies in a temporary folder.
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"

using linuxbee::ReadResult;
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

// The `mean` atom of a freeform item in Apple's name space, its `name` atom, and its one `data`
// atom, marked as text (data type 1, locale 0), holding `payload`, one after the other: the item as
// the file holds it, name space, name, type and bytes.
QByteArray itemBytes(const QByteArray &name, const QByteArray &payload)
{
    const QByteArray mean("com.apple.iTunes");
    QByteArray out = be32(12 + int(mean.size())) + QByteArray("mean") + QByteArray(4, '\0') + mean;
    out += be32(12 + int(name.size())) + QByteArray("name") + QByteArray(4, '\0') + name;
    out += be32(16 + int(payload.size())) + QByteArray("data") + QByteArray("\0\0\0\x01", 4)
        + QByteArray(4, '\0') + payload;
    return out;
}

struct Raw {
    const char *label;
    QByteArray name;
    QByteArray payload;
};

QList<Raw> raws()
{
    return {
        { "Encoding Params", QByteArray("Encoding Params"),
            QByteArray("vers\0\0\0\x01" "acbf\0\0\0\x02" "brat\0\x01\xf4\0" "cdcv\0\x01\x05\x81", 32) },
        { "LATIN (Latin-1, not UTF-8)", QByteArray("LATIN"), QByteArray("caf\xe9", 4) },
        { "NULTEXT (a zero byte in ASCII)", QByteArray("NULTEXT"), QByteArray("ab\0cd", 5) },
    };
}

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly))
        return { };
    return in.readAll();
}

QMap<QString, QStringList> otherOf(const QString &path)
{
    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    return linuxbee::readTags(path, options).tags.other;
}

} // namespace

class TagWriteMp4RawFreeTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void theFixtureHoldsTheItemsAsBytes();
    void theReaderDoesNotShowThem();
    void aSaveKeepsThemByteForByte_data();
    void aSaveKeepsThemByteForByte();

private:
    QString copy();
    QTemporaryDir m_dir;
    int m_counter = 0;
    QString m_work;
};

void TagWriteMp4RawFreeTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QVERIFY(QDir().mkpath(m_work));
}

QString TagWriteMp4RawFreeTest::copy()
{
    const QString target = m_work + QStringLiteral("/rawfree.m4a");
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/rawfree.m4a"), target))
        QTest::qFail("could not copy the fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// The rig: each item is in the fixture once, as bytes marked as text. If this fails, the rows after
// it test nothing.
void TagWriteMp4RawFreeTest::theFixtureHoldsTheItemsAsBytes()
{
    const QByteArray file = bytesOf(copy());
    QVERIFY(!file.isEmpty());
    for (const Raw &raw : raws())
        QVERIFY2(file.count(itemBytes(raw.name, raw.payload)) == 1, raw.label);
}

// R-RAW: such an item is not text, and is not shown; an item that is text is shown as before.
void TagWriteMp4RawFreeTest::theReaderDoesNotShowThem()
{
    const QString file = copy();
    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    const ReadResult read = linuxbee::readTags(file, options);
    QCOMPARE(int(read.status), int(ReadResult::Status::Ok));
    for (const char *key : { "ENCODING PARAMS", "LATIN", "NULTEXT" })
        QVERIFY2(!read.tags.other.contains(QLatin1String(key)), key);
    QCOMPARE(read.tags.other.value(QStringLiteral("ITUNNORM")),
        QStringList({ QStringLiteral(" 00000A1B 00000B2C") }));
}

// W-RAW: after any save the items are in the file as they were (name, data type and bytes, once
// each), whatever the save changed; the save itself is done.
void TagWriteMp4RawFreeTest::aSaveKeepsThemByteForByte_data()
{
    QTest::addColumn<QString>("what");
    QTest::newRow("Title") << QStringLiteral("title");
    QTest::newRow("Track# and Track Count") << QStringLiteral("track");
    QTest::newRow("a text freeform item (iTunNORM)") << QStringLiteral("itunnorm");
    QTest::newRow("Remove Tags, all tags") << QStringLiteral("removeAll");
    QTest::newRow("two saves in a row") << QStringLiteral("twice");
}

void TagWriteMp4RawFreeTest::aSaveKeepsThemByteForByte()
{
    QFETCH(QString, what);
    const QString file = copy();
    TagChanges change;
    if (what == QLatin1String("title") || what == QLatin1String("twice")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("Saved") });
    } else if (what == QLatin1String("track")) {
        change.fields.insert(QStringLiteral("Track#"), { QStringLiteral("7") });
        change.fields.insert(QStringLiteral("Track Count"), { QStringLiteral("9") });
    } else if (what == QLatin1String("itunnorm")) {
        change.other.insert(QStringLiteral("ITUNNORM"), { QStringLiteral(" 00000C3D 00000D4E") });
    } else {
        linuxbee::ReadOptions options;
        options.pictures = false;
        options.pictureData = false;
        RemoveOptions all;
        all.allTags = true;
        change = linuxbee::removeTags(linuxbee::readTags(file, options).tags, all);
    }
    WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    if (what == QLatin1String("twice")) {
        TagChanges again;
        again.fields.insert(QStringLiteral("Title"), { QStringLiteral("Saved again") });
        wrote = linuxbee::writeTags(file, again);
        QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    }

    const QByteArray bytes = bytesOf(file);
    for (const Raw &raw : raws())
        QVERIFY2(bytes.count(itemBytes(raw.name, raw.payload)) == 1, raw.label);

    // The save did what it was asked.
    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    const auto tags = linuxbee::readTags(file, options).tags;
    if (what == QLatin1String("title"))
        QCOMPARE(tags.fields.value(QStringLiteral("Title")), QStringList({ QStringLiteral("Saved") }));
    if (what == QLatin1String("twice"))
        QCOMPARE(tags.fields.value(QStringLiteral("Title")),
            QStringList({ QStringLiteral("Saved again") }));
    if (what == QLatin1String("track"))
        QCOMPARE(tags.fields.value(QStringLiteral("Track#")), QStringList({ QStringLiteral("7") }));
    if (what == QLatin1String("itunnorm")) {
        // Whether the writer keeps a value's leading space is not this test's question.
        const QStringList norm = tags.other.value(QStringLiteral("ITUNNORM"));
        QCOMPARE(norm.size(), 1);
        QCOMPARE(norm.first().trimmed(), QStringLiteral("00000C3D 00000D4E"));
    }
    if (what == QLatin1String("removeAll")) {
        QVERIFY2(tags.fields.isEmpty(), "Remove Tags left a field");
        QVERIFY2(otherOf(file).isEmpty(), "Remove Tags left a key it shows");
    }
}

QTEST_GUILESS_MAIN(TagWriteMp4RawFreeTest)
#include "tst_tagwrite_mp4_rawfree.moc"
