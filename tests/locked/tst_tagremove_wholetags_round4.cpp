// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 4: the locks the review of round 3 found missing: two
// APEv2 tags, items that do not fill the tag, a tag of pictures only left Unchanged, a binary item
// whose key begins "Cover" but is not cover art; and a tag the keep cannot place counts no unread
// item). Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/tag-writing.md (W-WHOLE-OUT, rounds 3 and 4), tag-reading.md (R-HIDDEN,
// rounds 3 and 4). The review of round 3 (logs/review-fix-remove-whole-tag-round3-review.md: S4 h15,
// S5 h10 h20, S6 q22, S10; item 4, t08 p04 h11). Each file is made here byte by byte.
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <tuple>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tags/wholetags.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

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

// ---- APEv2, by the format (apev2 2.000: a header, the items, a footer) ----

// ---- RIFF, by the format ----

// An ID3v2.4 header with `body` bytes after it, the size synchsafe; `raw` (a body under 128):
// the last size byte has its top bit set, which a synchsafe size never has.
QByteArray id3Header(quint32 body, bool raw = false)
{
    QByteArray out = QByteArray("ID3") + char(4) + char(0) + char(0);
    for (int shift = 21; shift > 0; shift -= 7)
        out += char((body >> shift) & 0x7f);
    out += raw ? char(quint8(body & 0x7f) | 0x80) : char(body & 0x7f);
    return out;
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


QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
}

// An APEv2 tag (header, items, footer) of items given with their flags: 0 text, 2 binary, 4 a link.
QByteArray apeTagOf(const QList<std::tuple<quint32, QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &[flags, key, value] : items)
        body += le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(quint32(items.size()))
            + le32(flags) + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

// A PNG's first bytes, named as the cover: an APEv2 cover art item's value.
QByteArray coverValue()
{
    return QByteArray("front.png") + '\0' + QByteArray::fromHex("89504e470d0a1a0a0000000d49484452")
        + QByteArray(48, 'p');
}

QByteArray id3Of(const QByteArray &frames)
{
    return id3Header(quint32(frames.size())) + frames;
}

TrackTags readWithPictures(const QString &path)
{
    return readTags(path).tags;
}

// An APEv2 footer and its items with no header, though the footer's flags say there is one (h08).
QByteArray apeFooterClaimingAHeader(const QList<std::tuple<quint32, QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &[flags, key, value] : items)
        body += le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
    return body + QByteArray("APETAGEX") + le32(2000) + le32(quint32(body.size() + 32))
        + le32(quint32(items.size())) + le32(0x80000000u) + QByteArray(8, '\0');
}

// An APEv2 tag whose footer counts `count` items over `body` (S5: count 0, or bytes after the last).
QByteArray apeTagCounting(const QByteArray &body, quint32 count)
{
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(count) + le32(flags)
            + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

QByteArray apeItemBytes(quint32 flags, const QByteArray &key, const QByteArray &value)
{
    return le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
}

WriteResult removeAllFrom(const QString &path)
{
    RemoveOptions all;
    all.allTags = true;
    return writeTags(path, removeTags(readWithPictures(path), all));
}

}

class TagRemoveWholeTagsRound4Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void anApeTagThatCannotBeTakenOutRightIsRefused_data();
    void anApeTagThatCannotBeTakenOutRightIsRefused();
    void aTagOfPicturesOnlyIsUnchanged();
    void aBinaryItemThatIsNotCoverArtGoes();
    void aTagTheKeepCannotPlaceCountsNoUnreadItem();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagRemoveWholeTagsRound4Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagRemoveWholeTagsRound4Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagRemoveWholeTagsRound4Test::anApeTagThatCannotBeTakenOutRightIsRefused_data()
{
    QTest::addColumn<QByteArray>("fixture");
    const QByteArray id3 = id3Of(titleFrame("id3 title"));
    const QByteArray front = apeItemBytes(2u, "Cover Art (Front)", coverValue());
    const QByteArray title = apeItemBytes(0u, "Title", "ape title");
    QTest::newRow("S4, h15: two APEv2 tags, both with cover art")
        << id3 + mp3Audio() + apeTagCounting(front + title, 2)
            + apeTagCounting(apeItemBytes(2u, "Cover Art (Back)", coverValue())
                    + apeItemBytes(0u, "Artist", "ape artist"),
                2);
    QTest::newRow("S5, h10: a count of 0 over items") << id3 + mp3Audio() + apeTagCounting(front + title, 0);
    QTest::newRow("S5, h20: bytes after the last counted item")
        << id3 + mp3Audio() + apeTagCounting(front + QByteArray(9, '\0'), 1);
}

void TagRemoveWholeTagsRound4Test::anApeTagThatCannotBeTakenOutRightIsRefused()
{
    // W-WHOLE-OUT round 3: an APEv2 tag whose items cannot be read, or that leaves a second tag in
    // the copy, is not taken out. The change is Failed with the words, and the file is as it was.
    QFETCH(QByteArray, fixture);
    const QString path = place("f.mp3");
    put(path, fixture);
    const WriteResult wrote = removeAllFrom(path);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QVERIFY(!wrote.problems.isEmpty());
    QVERIFY2(wrote.problems.first().startsWith(
                 QStringLiteral("the APEv2 tag or INFO chunk could not be taken out: ")),
        qPrintable(wrote.problems.first()));
    QCOMPARE(bytesOf(path), fixture);
}

void TagRemoveWholeTagsRound4Test::aTagOfPicturesOnlyIsUnchanged()
{
    // S6, q22: an MP3 with no ID3v2 tag and an APEv2 tag of cover art only, in the form Remove all
    // makes. Remove all wants it as it is: Unchanged, nothing written.
    const QByteArray fixture = mp3Audio() + apeTagOf({ { 2u, "Cover Art (Front)", coverValue() } });
    const QString path = place("f.mp3");
    put(path, fixture);
    const QDateTime before = QFileInfo(path).lastModified();
    QTest::qWait(20);
    const WriteResult wrote = removeAllFrom(path);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Unchanged));
    QCOMPARE(bytesOf(path), fixture);
    QCOMPARE(QFileInfo(path).lastModified(), before);
}

void TagRemoveWholeTagsRound4Test::aBinaryItemThatIsNotCoverArtGoes()
{
    // S10: a binary item "Coverage" is not cover art (its key does not begin "Cover Art"). It is an
    // item linuxBee cannot read, so it is named, and Remove all deletes it; the cover art stays.
    const QByteArray cover = coverValue();
    const QByteArray fixture = id3Of(titleFrame("id3 title")) + mp3Audio()
        + apeTagOf({ { 0u, "Title", "ape title" }, { 2u, "Coverage", "\x01\x02\x03\x04" },
            { 2u, "Cover Art (Front)", cover } });
    const QString path = place("f.mp3");
    put(path, fixture);
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->unread, 1);
    const WriteResult wrote = removeAllFrom(path);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    const QByteArray now = bytesOf(path);
    QVERIFY(!now.contains("Coverage"));
    QVERIFY(now.contains(apeTagOf({ { 2u, "Cover Art (Front)", cover } })));
    QCOMPARE(readWithPictures(path).pictures.size(), 1);
}

void TagRemoveWholeTagsRound4Test::aTagTheKeepCannotPlaceCountsNoUnreadItem()
{
    // R-HIDDEN round 4 (the review's item 4): the footer claims a header that is not there, so
    // Undo's keep cannot place the tag, though the tag library reads its items. No item is counted
    // as unread; its Title, which the file does not show, is named.
    const QString path = place("f.mp3");
    put(path, id3Of(titleFrame("id3 title")) + mp3Audio()
            + apeFooterClaimingAHeader({ { 0u, "Title", "ape title" } }));
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->keys, QStringList { QStringLiteral("Title") });
    QCOMPARE(hidden->unread, 0);
}

QTEST_MAIN(TagRemoveWholeTagsRound4Test)
#include "tst_tagremove_wholetags_round4.moc"
