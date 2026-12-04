// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 3, the review: an APEv2 tag the keep cannot place is
// not taken out either). Proposed by the reviewer of round 3, not the builder.
//
// Expected values: docs/spec/tag-writing.md (W-WHOLE-OUT, round 3: "An APEv2 tag whose items cannot
// be read is not taken out: the change is Failed"; "the pictures stay"). A tag whose footer says
// it has a header that is not there is read by the tag library (its cover art shows), but its
// bytes cannot be kept, so its items cannot be read either. Remove all without the pictures,
// through writeTags itself (as `linuxbeectl tagtool remove --all` saves), must leave the file
// byte for byte and its cover art showing. Each file is made here byte by byte.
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

QByteArray apeItem(const QByteArray &key, const QByteArray &value, quint32 flags)
{
    return le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
}

// An APEv2 footer that says the tag has a header (flags bit 31), with no header in front.
QByteArray apeFooterOnlyClaimingAHeader(const QList<QByteArray> &items)
{
    QByteArray body;
    for (const QByteArray &item : items)
        body += item;
    return body + "APETAGEX" + le32(2000) + le32(quint32(body.size() + 32))
        + le32(quint32(items.size())) + le32(0x80000000u) + QByteArray(8, '\0');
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

QByteArray id3v2Title(const QByteArray &title)
{
    const QByteArray text = QByteArray(1, '\3') + title;
    QByteArray frame = QByteArray("TIT2") + le32(0) + QByteArray(2, '\0') + text;
    // synchsafe frame size (small)
    frame[4] = 0;
    frame[5] = 0;
    frame[6] = char((text.size() >> 7) & 0x7f);
    frame[7] = char(text.size() & 0x7f);
    QByteArray head = QByteArray("ID3") + char(4) + char(0) + char(0);
    const int n = int(frame.size());
    head += char((n >> 21) & 0x7f);
    head += char((n >> 14) & 0x7f);
    head += char((n >> 7) & 0x7f);
    head += char(n & 0x7f);
    return head + frame;
}

int picturesShown(const QString &path)
{
    return int(readTags(path, ReadOptions { true, false }).tags.pictures.size());
}

}

class TagRemoveWholeTagsRound3Review : public QObject {
    Q_OBJECT

private slots:
    void aTagTheKeepCannotPlaceKeepsItsPicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("noheader.mp3"));
        const QByteArray jpeg = QByteArray("\xff\xd8\xff\xe0", 4) + QByteArray(300, 'J');
        const QByteArray file = id3v2Title("id3 title") + mp3Audio()
            + apeFooterOnlyClaimingAHeader({ apeItem("Title", "ape title", 0),
                apeItem("Cover Art (Front)", QByteArray("front.jpg") + '\0' + jpeg, 2) });
        put(path, file);
        // The tag library reads the tag: its cover art shows.
        QCOMPARE(picturesShown(path), 1);

        const ReadResult read = readTags(path, ReadOptions { true, false });
        QCOMPARE(read.status, ReadResult::Status::Ok);
        RemoveOptions options;
        options.allTags = true; // Embedded pictures not ticked
        const TagChanges changes = removeTags(read.tags, options);
        QVERIFY(changes.apeTag.has_value());
        const WriteResult result = writeTags(path, changes);

        // The pictures stay: either the file is as it was (Failed, a doubt), or its cover art
        // still shows. Either way the picture is not lost.
        QCOMPARE(picturesShown(path), 1);
        QCOMPARE(result.status, WriteResult::Status::Failed);
        QCOMPARE(bytesOf(path), file);
    }

    // The rule the round-3 rows do not lock alone: a tag whose items cannot be read (here its
    // footer counts more items than it holds) is refused, its cover art kept.
    void aTagWhoseItemsCannotBeReadKeepsItsPicture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("badcount.mp3"));
        const QByteArray jpeg = QByteArray("\xff\xd8\xff\xe0", 4) + QByteArray(300, 'J');
        const QByteArray body
            = apeItem("Cover Art (Front)", QByteArray("front.jpg") + '\0' + jpeg, 2)
            + apeItem("Title", "ape title", 0);
        const auto edge = [&](quint32 flags) {
            return QByteArray("APETAGEX") + le32(2000) + le32(quint32(body.size() + 32))
                + le32(0xffffffffu) + le32(flags) + QByteArray(8, '\0');
        };
        const QByteArray file
            = id3v2Title("id3 title") + mp3Audio() + edge(0xA0000000u) + body + edge(0x80000000u);
        put(path, file);
        QCOMPARE(picturesShown(path), 1);

        const ReadResult read = readTags(path, ReadOptions { true, false });
        QCOMPARE(read.status, ReadResult::Status::Ok);
        RemoveOptions options;
        options.allTags = true;
        const WriteResult result = writeTags(path, removeTags(read.tags, options));

        QCOMPARE(picturesShown(path), 1);
        QCOMPARE(result.status, WriteResult::Status::Failed);
        QCOMPARE(bytesOf(path), file);
    }
};

QTEST_GUILESS_MAIN(TagRemoveWholeTagsRound3Review)
#include "tst_tagremove_wholetags_round3_review.moc"
