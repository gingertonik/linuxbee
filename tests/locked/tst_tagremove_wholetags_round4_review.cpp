// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 4, the review: a tag the keep cannot place is not
// taken out with Embedded pictures ticked either, and the refusal says why in true words).
// Proposed by the reviewer of round 4, not the builder.
//
// Expected values: docs/spec/tag-writing.md (W-WHOLE-OUT, round 4: "Nor is an APEv2 tag that
// Undo's keep cannot place ... taken out ... even where the tag library reads it: the change is
// Failed ... and the file is as it was"), with no word about the pictures; tag-reading.md
// (R-HIDDEN, round 4: such a tag counts no item as unread, because "Remove all refuses such a
// file"). The window already refuses such a file (TagUndo: "the earlier APEv2 tag could not be
// kept: ..."); these rows drive writeTags itself, as `linuxbeectl tagtool remove --all --pictures`
// saves. Each file is made here byte by byte.
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"

using namespace linuxbee;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

QByteArray syncsafe(quint32 n)
{
    QByteArray out;
    out += char((n >> 21) & 0x7f);
    out += char((n >> 14) & 0x7f);
    out += char((n >> 7) & 0x7f);
    out += char(n & 0x7f);
    return out;
}

QByteArray apeItem(const QByteArray &key, const QByteArray &value, quint32 flags)
{
    return le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
}

QByteArray apeEdge(quint32 size, quint32 count, quint32 flags)
{
    return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(count) + le32(flags)
        + QByteArray(8, '\0');
}

QByteArray jpeg()
{
    return QByteArray("\xff\xd8\xff\xe0", 4) + QByteArray(300, 'J');
}

// basic.mp3's audio, with no tag at either end.
QByteArray mp3Audio()
{
    QByteArray audio = bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"));
    if (audio.startsWith("ID3")) {
        const auto b = [&](int i) { return quint32(quint8(audio.at(i)) & 0x7f); };
        audio = audio.mid(10 + int((b(6) << 21) | (b(7) << 14) | (b(8) << 7) | b(9)));
    }
    if (audio.size() >= 128 && audio.mid(audio.size() - 128, 3) == "TAG")
        audio.chop(128);
    return audio;
}

QByteArray id3v24Frame(const QByteArray &id, const QByteArray &content)
{
    return id + syncsafe(quint32(content.size())) + QByteArray(2, '\0') + content;
}

// An ID3v2.4 tag with a Title and, when asked, a front cover (APIC).
QByteArray id3v2(bool withPicture)
{
    QByteArray frames = id3v24Frame("TIT2", QByteArray(1, '\3') + "id3 title");
    if (withPicture)
        frames += id3v24Frame(
            "APIC", QByteArray(1, '\0') + "image/jpeg" + '\0' + char(3) + '\0' + jpeg());
    return QByteArray("ID3") + char(4) + char(0) + char(0) + syncsafe(quint32(frames.size()))
        + frames;
}

QByteArray fourTextItems()
{
    return apeItem("Album", "ape album", 0) + apeItem("Title", "ape title", 0)
        + apeItem("Artist", "ape artist", 0) + apeItem("Comment", "ape comment", 0);
}

WriteResult removeAll(const QString &path, bool pictures, TagChanges *asked = nullptr)
{
    const ReadResult read = readTags(path, ReadOptions { true, false });
    if (read.status != ReadResult::Status::Ok)
        return { };
    RemoveOptions options;
    options.allTags = true;
    options.removePictures = pictures;
    const TagChanges changes = removeTags(read.tags, options);
    if (asked)
        *asked = changes;
    return writeTags(path, changes);
}

const QString kPrefix = QStringLiteral("the APEv2 tag or INFO chunk could not be taken out: ");

}

class TagRemoveWholeTagsRound4Review : public QObject {
    Q_OBJECT

private slots:
    void aTagTheKeepCannotPlaceIsNotTakenOutWithThePictures_data()
    {
        QTest::addColumn<QByteArray>("fixture");
        const QByteArray items = fourTextItems();
        const quint32 size = quint32(items.size() + 32);
        // fx h03: a whole tag (header, four text items) whose footer gives a size of 0. The tag
        // library does not read its items; Undo's keep cannot place it.
        QTest::newRow("h03 shape: footer size 0, four text items, an ID3v2 front cover")
            << id3v2(true) + mp3Audio() + apeEdge(size, 4, 0xA0000000u) + items
                + apeEdge(0, 4, 0x80000000u);
        // fx h06: the same with a footer size that lies small.
        QTest::newRow("h06 shape: footer size too small, four text items, an ID3v2 front cover")
            << id3v2(true) + mp3Audio() + apeEdge(size, 4, 0xA0000000u) + items
                + apeEdge(64, 4, 0x80000000u);
        // gen4 h08: a footer that claims a header that is not there; the tag library reads it.
        const QByteArray body = apeItem("Title", "ape title", 0)
            + apeItem("Cover Art (Front)", QByteArray("front.jpg") + '\0' + jpeg(), 2);
        QTest::newRow("h08 shape: a footer claiming a header, Title and cover art") << id3v2(false)
                + mp3Audio() + body + apeEdge(quint32(body.size() + 32), 2, 0x80000000u);
    }

    // Remove all with Embedded pictures ticked: the change sets `pictures`, and still a tag the
    // keep cannot place is not taken out. Round 4 took it out (the tag library strips what it
    // reads: for h03 and h06 only the footer, leaving the header and the four items as dead bytes),
    // and named nothing, since such a tag now counts no unread item.
    void aTagTheKeepCannotPlaceIsNotTakenOutWithThePictures()
    {
        QFETCH(QByteArray, fixture);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("f.mp3"));
        put(path, fixture);
        TagChanges asked;
        const WriteResult result = removeAll(path, true, &asked);
        QVERIFY(asked.apeTag.has_value());
        QVERIFY(asked.pictures.has_value());
        QCOMPARE(int(result.status), int(WriteResult::Status::Failed));
        QVERIFY(!result.problems.isEmpty());
        QVERIFY2(result.problems.first().startsWith(kPrefix), qPrintable(result.problems.first()));
        QCOMPARE(bytesOf(path), fixture);
    }

    // The words of the refusal: a tag the keep cannot place is refused because it cannot be
    // kept, as the window says it ("could not be kept"), not because its items cannot be read:
    // the tag library reads every item of this one (the confirm names its Title).
    void aTagTheKeepCannotPlaceIsRefusedInTrueWords()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("f.mp3"));
        const QByteArray body = apeItem("Title", "ape title", 0)
            + apeItem("Cover Art (Front)", QByteArray("front.jpg") + '\0' + jpeg(), 2);
        const QByteArray fixture
            = id3v2(false) + mp3Audio() + body + apeEdge(quint32(body.size() + 32), 2, 0x80000000u);
        put(path, fixture);
        const WriteResult result = removeAll(path, false);
        QCOMPARE(int(result.status), int(WriteResult::Status::Failed));
        QVERIFY(!result.problems.isEmpty());
        const QString words = result.problems.first();
        QVERIFY2(words.startsWith(kPrefix), qPrintable(words));
        QVERIFY2(!words.contains(QStringLiteral("could not be read")), qPrintable(words));
        QVERIFY2(words.contains(QStringLiteral("could not be kept")), qPrintable(words));
        QCOMPARE(bytesOf(path), fixture);
    }
};

QTEST_GUILESS_MAIN(TagRemoveWholeTagsRound4Review)
#include "tst_tagremove_wholetags_round4_review.moc"
