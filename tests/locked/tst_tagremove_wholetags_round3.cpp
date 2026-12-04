// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 3: Remove all keeps an MP3's APEv2 cover art unless the
// pictures go too; R-HIDDEN counts the items linuxBee cannot read and names eight keys at most; a key
// in another case is not hidden). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-WHOLE-OUT, round 3), tag-reading.md (R-HIDDEN,
// round 3). The review of round 2 (logs/review-fix-remove-whole-tag-round2-review.md: p13, p14, m04;
// m05, m06, m21, w03, w07, w17; K1b). Each file is made here byte by byte.
#include <QDir>
#include <QFile>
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

struct Chunk {
    QByteArray id;
    QByteArray bytes; // with its header and pad byte
};

QList<Chunk> chunks(const QByteArray &bytes)
{
    QList<Chunk> out;
    if (bytes.left(4) != "RIFF" || bytes.mid(8, 4) != "WAVE")
        return out;
    qsizetype at = 12;
    while (at + 8 <= bytes.size()) {
        const quint32 n = qFromLittleEndian<quint32>(bytes.constData() + at + 4);
        const qsizetype next = qMin(bytes.size(), at + 8 + qsizetype(n) + qsizetype(n & 1u));
        out.append({ bytes.mid(at, 4) == "LIST" ? QByteArray("LIST/") + bytes.mid(at + 8, 4)
                                                : bytes.mid(at, 4),
            bytes.mid(at, next - at) });
        at = next;
    }
    return out;
}

QByteArray riffOf(const QByteArray &body)
{
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

// basic.wav's chunks (fmt, data, id3), each with its header and pad byte.
QList<QByteArray> wavParts()
{
    QList<QByteArray> out;
    for (const Chunk &chunk : chunks(bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.wav"))))
        out << chunk.bytes;
    return out;
}

QByteArray infoWith(const QList<QPair<QByteArray, QByteArray>> &items)
{
    QByteArray body = "INFO";
    for (const auto &item : items) {
        QByteArray value = item.second + '\0';
        body += item.first + le32(quint32(value.size())) + value;
        if (value.size() & 1)
            body += '\0';
    }
    return QByteArray("LIST") + le32(quint32(body.size())) + body;
}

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

QByteArray txxxFrame(const QByteArray &description, const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + description + '\0' + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TXXX") + size + QByteArray(2, '\0') + content;
}

QByteArray id3Of(const QByteArray &frames)
{
    return id3Header(quint32(frames.size())) + frames;
}

QByteArray riffBody(const QList<QByteArray> &chunksIn)
{
    QByteArray body;
    for (const QByteArray &one : chunksIn)
        body += one;
    return riffOf(body);
}

TrackTags readWithPictures(const QString &path)
{
    return readTags(path).tags;
}

}

class TagRemoveWholeTagsRound3Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void anApePictureStaysWhenRemoveAllLeavesThePictures_data();
    void anApePictureStaysWhenRemoveAllLeavesThePictures();
    void anApeTagOfPicturesOnlyIsLeftAsItIs();
    void removeAllWithThePicturesTakesTheApeTagWhole();
    void whatCannotBeReadIsCounted_data();
    void whatCannotBeReadIsCounted();
    void theWordsNameEightKeysAtMost();
    void aKeyInAnotherCaseIsNotHidden();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagRemoveWholeTagsRound3Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagRemoveWholeTagsRound3Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagRemoveWholeTagsRound3Test::anApePictureStaysWhenRemoveAllLeavesThePictures_data()
{
    QTest::addColumn<bool>("withId3");
    QTest::newRow("ID3v2, APEv2 with a Title and cover art (m04, p13)") << true;
    QTest::newRow("APEv2 only, a Title and cover art (p14)") << false;
}

void TagRemoveWholeTagsRound3Test::anApePictureStaysWhenRemoveAllLeavesThePictures()
{
    // W-WHOLE-OUT round 3: "Embedded pictures stay". Remove all, without the pictures, leaves the
    // APEv2 tag holding only its cover art; the picture is shown as before. Undo gives the whole tag
    // back.
    QFETCH(bool, withId3);
    const QByteArray cover = coverValue();
    const QByteArray ape = apeTagOf({ { 0u, "Title", "ape title" }, { 2u, "Cover Art (Front)", cover } });
    const QByteArray fixture
        = (withId3 ? id3Of(titleFrame("id3 title")) : QByteArray()) + mp3Audio() + ape;
    const QString path = place("f.mp3");
    put(path, fixture);
    const TrackTags before = readWithPictures(path);
    QCOMPARE(before.pictures.size(), 1);
    const QByteArray picture = before.pictures.first().data;

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    RemoveOptions all;
    all.allTags = true;
    const WriteResult wrote = undo.write(path, removeTags(before, all));
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    const TrackTags after = readWithPictures(path);
    for (const QStringList &values : after.fields)
        QVERIFY(values.isEmpty());
    QCOMPARE(after.pictures.size(), 1);
    QCOMPARE(after.pictures.first().data, picture);
    const QByteArray now = bytesOf(path);
    QVERIFY(!now.contains("ape title"));
    QVERIFY(now.contains(apeTagOf({ { 2u, "Cover Art (Front)", cover } })));

    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(readWithPictures(path).fields, before.fields);
    QVERIFY(bytesOf(path).contains(ape));
}

void TagRemoveWholeTagsRound3Test::anApeTagOfPicturesOnlyIsLeftAsItIs()
{
    // W-WHOLE-OUT round 3: an APEv2 tag that holds nothing but cover art is what Remove all wants
    // already: its bytes do not change.
    const QByteArray ape = apeTagOf({ { 2u, "Cover Art (Front)", coverValue() } });
    const QString path = place("f.mp3");
    put(path, id3Of(titleFrame("id3 title")) + mp3Audio() + ape);
    RemoveOptions all;
    all.allTags = true;
    const WriteResult wrote = writeTags(path, removeTags(readWithPictures(path), all));
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QVERIFY(bytesOf(path).endsWith(ape) || bytesOf(path).contains(ape));
    QCOMPARE(readWithPictures(path).pictures.size(), 1);
}

void TagRemoveWholeTagsRound3Test::removeAllWithThePicturesTakesTheApeTagWhole()
{
    // With Embedded pictures ticked as well, the APEv2 tag goes whole, its cover art with it.
    const QByteArray ape = apeTagOf({ { 0u, "Title", "ape title" }, { 2u, "Cover Art (Front)", coverValue() } });
    const QString path = place("f.mp3");
    put(path, id3Of(titleFrame("id3 title")) + mp3Audio() + ape);
    RemoveOptions both;
    both.allTags = true;
    both.removePictures = true;
    const WriteResult wrote = writeTags(path, removeTags(readWithPictures(path), both));
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QVERIFY(!bytesOf(path).contains("APETAGEX"));
    QCOMPARE(readWithPictures(path).pictures.size(), 0);
}

void TagRemoveWholeTagsRound3Test::whatCannotBeReadIsCounted_data()
{
    QTest::addColumn<QByteArray>("fixture");
    QTest::addColumn<QString>("suffix");
    QTest::addColumn<QStringList>("wantKeys");
    QTest::addColumn<int>("wantUnread");
    const QByteArray id3 = id3Of(titleFrame("id3 title"));
    const QList<QByteArray> parts = wavParts();
    QTest::newRow("APEv2: a binary item, a link, a key outside ASCII (m05, m06, m21)")
        << id3 + mp3Audio()
            + apeTagOf({ { 0u, "Title", "ape title" }, { 2u, "Blob", "\x01\x02\x03" },
                { 4u, "Link", "http://example.invalid/x" }, { 0u, "K\xc3\xbcnstler", "someone" } })
        << QStringLiteral("mp3") << QStringList { QStringLiteral("Title") } << 3;
    QTest::newRow("APEv2 only, one binary item")
        << mp3Audio() + apeTagOf({ { 2u, "Blob", "\x01\x02\x03" } }) << QStringLiteral("mp3")
        << QStringList() << 1;
    QTest::newRow("APEv2 cover art only: shown, so nothing hidden")
        << id3 + mp3Audio() + apeTagOf({ { 2u, "Cover Art (Front)", coverValue() } })
        << QStringLiteral("mp3") << QStringList() << -1;
    QTest::newRow("INFO with an ID nobody reads, behind an ID3 chunk (w03)")
        << riffBody({ parts.at(0), infoWith({ { "INAM", "info title" }, { "IXYZ", "zz" } }), parts.at(1),
               parts.at(2) })
        << QStringLiteral("wav") << QStringList { QStringLiteral("Title") } << 1;
    QTest::newRow("INFO in Latin-1 (w17)")
        << riffBody({ parts.at(0), infoWith({ { "INAM", "caf\xe9" } }), parts.at(1) })
        << QStringLiteral("wav") << QStringList() << 1;
    QTest::newRow("a second INFO chunk (w07)")
        << riffBody({ parts.at(0), infoWith({ { "INAM", "info title" } }), parts.at(1),
               infoWith({ { "IART", "second artist" }, { "ICMT", "second comment" } }) })
        << QStringLiteral("wav") << QStringList() << 2;
}

void TagRemoveWholeTagsRound3Test::whatCannotBeReadIsCounted()
{
    // R-HIDDEN round 3: an item the reader takes neither as text nor as a picture is counted, so
    // that Remove all names it before it deletes it. wantUnread -1: nothing is hidden at all.
    QFETCH(QByteArray, fixture);
    QFETCH(QString, suffix);
    QFETCH(QStringList, wantKeys);
    QFETCH(int, wantUnread);
    const QString path = place(suffix == QLatin1String("wav") ? "f.wav" : "f.mp3");
    put(path, fixture);
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QCOMPARE(hidden.has_value(), wantUnread >= 0);
    if (hidden) {
        QCOMPARE(hidden->keys, wantKeys);
        QCOMPARE(hidden->unread, wantUnread);
    }
    QCOMPARE(bytesOf(path), fixture);
}

void TagRemoveWholeTagsRound3Test::theWordsNameEightKeysAtMost()
{
    // R-HIDDEN round 3, the words: eight keys at most, then ", and N more"; then "; N items
    // linuxBee cannot read" (one: "1 item").
    HiddenWholeTag h;
    h.kind = QStringLiteral("APEv2 tag");
    h.keys = { QStringLiteral("Title"), QStringLiteral("Artist") };
    QCOMPARE(hiddenWholeTagWords(h), QStringLiteral("Title, Artist"));
    h.unread = 1;
    QCOMPARE(hiddenWholeTagWords(h), QStringLiteral("Title, Artist; 1 item linuxBee cannot read"));
    h.keys.clear();
    h.unread = 3;
    QCOMPARE(hiddenWholeTagWords(h), QStringLiteral("3 items linuxBee cannot read"));
    for (int i = 1; i <= 10; ++i)
        h.keys.append(QStringLiteral("K%1").arg(i, 2, 10, QLatin1Char('0')));
    QCOMPARE(hiddenWholeTagWords(h),
        QStringLiteral("K01, K02, K03, K04, K05, K06, K07, K08, and 2 more; 3 items linuxBee cannot read"));
    h.unread = 0;
    h.keys = h.keys.mid(0, 9);
    QCOMPARE(hiddenWholeTagWords(h), QStringLiteral("K01, K02, K03, K04, K05, K06, K07, K08, and 1 more"));
    h.keys = h.keys.mid(0, 8);
    QCOMPARE(hiddenWholeTagWords(h), QStringLiteral("K01, K02, K03, K04, K05, K06, K07, K08"));
}

void TagRemoveWholeTagsRound3Test::aKeyInAnotherCaseIsNotHidden()
{
    // K1b: an APEv2 item "Rip Date" beside a TXXX "RIP DATE" of the same value is shown: the keys
    // are compared as the reader names them, not as the item spells them.
    const QString path = place("f.mp3");
    put(path, id3Of(titleFrame("same title") + txxxFrame("RIP DATE", "2020-01-01")) + mp3Audio()
            + apeTagOf({ { 0u, "Title", "same title" }, { 0u, "Rip Date", "2020-01-01" } }));
    QVERIFY(!hiddenWholeTag(path).has_value());
}

QTEST_MAIN(TagRemoveWholeTagsRound3Test)
#include "tst_tagremove_wholetags_round3.moc"
