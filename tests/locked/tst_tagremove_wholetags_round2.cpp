// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 2: a removal judged as Undo's keep judges it, so an
// INFO chunk that runs past the end of the file is never "taken out" with Ok; an APEv2 tag that
// shows nothing still goes; the RIFF size after Remove all). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone. Also R-HIDDEN: the tags Remove
// all deletes that linuxBee does not show (the owner's ruling, option 2, 12-03 19:19).
//
// Expected values: docs/spec/tag-writing.md (W-WHOLE-OUT, round 2), tag-reading.md (R-HIDDEN). The review of REMOVE-WHOLE
// (logs/review-fix-remove-whole-tag-review.md: x05, R6a, X2b). Each file is made here byte by byte.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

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

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

TrackTags tagsOf(const QString &path)
{
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    return readTags(path, o).tags;
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// ---- APEv2, by the format (apev2 2.000: a header, the items, a footer) ----

QByteArray apeTag(const QList<QPair<QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &item : items)
        body += le32(quint32(item.second.size())) + le32(0) + item.first + '\0' + item.second;
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(quint32(items.size()))
            + le32(flags) + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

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

QByteArray chunk(const QByteArray &id, const QByteArray &content)
{
    QByteArray out = id + le32(quint32(content.size())) + content;
    if (content.size() & 1)
        out += '\0';
    return out;
}

QByteArray kInfo()
{
    return infoWith({ { "INAM", "info title" }, { "IART", "info artist!" } });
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

// A WAV made from a list of words, in order:
//   fmt data INFO        basic.wav's fmt and data chunks; the INFO chunk of kInfo()
//   ID3r                 basic.wav's own ID3 chunk (real frames)
//   junk junkOdd         an `ID3 ` chunk of junk (even; odd, padded); junkOddNoPad: odd, last, no pad
//   id3e id3z id3p       an empty `id3 ` chunk; one holding a size-0 header; padding only
//   id3junk              an `id3 ` chunk of junk
//   JUNK JUNKodd         a JUNK chunk (even; odd, padded)
//   bext                 a broadcast-wave bext chunk (602 bytes)
//   dataOdd              an odd data chunk with its pad byte
//   dataTrunc            a data chunk claiming 64 bytes more than the file holds (last)
//   dataOddNoPad         an odd data chunk with no pad byte (last)
//   +N                   N zero bytes after the chunks, which the RIFF size counts
//   riff+N riff-N        the RIFF size N more or less than the file's
QByteArray wavOf(const QString &words)
{
    const QList<QByteArray> parts = wavParts();
    const QByteArray audio = parts.at(1).mid(8);
    QByteArray body;
    qint64 riffDelta = 0;
    for (const QString &word : words.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (word == QLatin1String("fmt"))
            body += parts.at(0);
        else if (word == QLatin1String("data"))
            body += parts.at(1);
        else if (word == QLatin1String("INFO"))
            body += kInfo();
        else if (word == QLatin1String("ID3r"))
            body += parts.at(2);
        else if (word == QLatin1String("junk"))
            body += chunk("ID3 ", QByteArray("not an id3 tag here!"));
        else if (word == QLatin1String("junkOdd"))
            body += chunk("ID3 ", QByteArray("odd junk"));
        else if (word == QLatin1String("junkOddNoPad"))
            body += QByteArray("ID3 ") + le32(9) + QByteArray("odd junk!");
        else if (word == QLatin1String("id3e"))
            body += chunk("id3 ", QByteArray());
        else if (word == QLatin1String("id3z"))
            body += chunk("ID3 ", id3Header(0));
        else if (word == QLatin1String("id3p"))
            body += chunk("ID3 ", id3Header(32) + QByteArray(32, '\0'));
        else if (word == QLatin1String("id3junk"))
            body += chunk("id3 ", QByteArray("more junk!"));
        else if (word == QLatin1String("bext"))
            body += chunk("bext", QByteArray("a recorder's description").leftJustified(602, '\0'));
        else if (word == QLatin1String("JUNK"))
            body += chunk("JUNK", QByteArray("abcd"));
        else if (word == QLatin1String("JUNKodd"))
            body += chunk("JUNK", QByteArray("abcde"));
        else if (word == QLatin1String("dataOdd"))
            body += chunk("data", audio.left(audio.size() | 1));
        else if (word == QLatin1String("dataTrunc"))
            body += QByteArray("data") + le32(quint32(audio.size() + 64)) + audio;
        else if (word == QLatin1String("dataOddNoPad"))
            body += QByteArray("data") + le32(quint32(audio.size() - 1)) + audio.left(audio.size() - 1);
        else if (word.startsWith(QLatin1String("riff")))
            riffDelta = word.mid(4).toLongLong();
        else if (word.startsWith(QLatin1Char('+')))
            body += QByteArray(word.mid(1).toInt(), '\0');
        else
            qFatal("wavOf: no such word");
    }
    QByteArray out = riffOf(body);
    qToLittleEndian<quint32>(quint32(qint64(out.size()) - 8 + riffDelta), out.data() + 4);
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


TagChanges removeAll(const QString &path)
{
    RemoveOptions all;
    all.allTags = true;
    return removeTags(tagsOf(path), all);
}

QStringList folderHolds(const QString &file)
{
    return QDir(QFileInfo(file).absolutePath())
        .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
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

QByteArray id3With(const QByteArray &title)
{
    const QByteArray frame = titleFrame(title);
    return id3Header(quint32(frame.size())) + frame;
}

const QList<QPair<QByteArray, QByteArray>> kThree
    = { { "Title", "ape title" }, { "Artist", "ape artist" }, { "Album", "ape album" } };

// The shapes of R-HIDDEN: id3Ape (an ID3v2 Title, the audio, an APEv2 tag of three items),
// apeOnly, id3SameApe (the APEv2 tag's one item is what the ID3v2 tag says), id3Only; or wav:WORDS.
QByteArray hiddenShape(const QString &kind)
{
    if (kind.startsWith(QLatin1String("wav:")))
        return wavOf(kind.mid(4));
    if (kind == QLatin1String("id3Ape"))
        return id3With("id3 title") + mp3Audio() + apeTag(kThree);
    if (kind == QLatin1String("apeOnly"))
        return mp3Audio() + apeTag(kThree);
    if (kind == QLatin1String("id3SameApe"))
        return id3With("same title") + mp3Audio() + apeTag({ { "Title", "same title" } });
    return id3With("id3 title") + mp3Audio();
}

QStringList inCatalogueOrder(const QStringList &fields)
{
    QStringList out;
    for (const QString &field : tagFieldNames()) {
        if (fields.contains(field))
            out.append(field);
    }
    return out;
}

// fmt, data, [an ID3 chunk,] then an INFO chunk (with two items, or none) whose size claims `past`
// bytes more than the file holds.
QByteArray infoPastTheEnd(bool withId3, bool items, quint32 past)
{
    const QList<QByteArray> parts = wavParts();
    QByteArray body = parts.at(0) + parts.at(1);
    if (withId3)
        body += parts.at(2);
    const QByteArray info = items ? kInfo() : infoWith({});
    body += info.left(4) + le32(qFromLittleEndian<quint32>(info.constData() + 4) + past) + info.mid(8);
    return riffOf(body);
}

}

class TagRemoveWholeTagsRound2Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void aCutInfoChunkIsNeverTakenOutWithOk_data();
    void aCutInfoChunkIsNeverTakenOutWithOk();
    void anApeTagThatShowsNothingIsTakenOutToo();
    void aWavLeftByRemoveAllHasItsRiffSizeRight_data();
    void aWavLeftByRemoveAllHasItsRiffSizeRight();
    void theHiddenWholeTagIsNamed_data();
    void theHiddenWholeTagIsNamed();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagRemoveWholeTagsRound2Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagRemoveWholeTagsRound2Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagRemoveWholeTagsRound2Test::aCutInfoChunkIsNeverTakenOutWithOk_data()
{
    QTest::addColumn<bool>("withId3");
    QTest::addColumn<bool>("items");
    QTest::addColumn<quint32>("past");
    QTest::newRow("x05: an ID3 chunk, INFO last, 500 bytes past the end") << true << true << 500u;
    QTest::newRow("INFO only, last, 500 bytes past the end") << false << true << 500u;
    QTest::newRow("INFO only, last, 1 byte past the end") << false << true << 1u;
    QTest::newRow("an INFO chunk with no item, 500 bytes past the end") << false << false << 500u;
}

void TagRemoveWholeTagsRound2Test::aCutInfoChunkIsNeverTakenOutWithOk()
{
    // W-WHOLE-OUT round 2: a plain writeTags, as the command line calls it, with no keep. The walk
    // stops before an INFO chunk that runs past the end, but the chunk is there: the removal is
    // Failed with the words, and the file is as it was.
    QFETCH(bool, withId3);
    QFETCH(bool, items);
    QFETCH(quint32, past);
    const QByteArray fixture = infoPastTheEnd(withId3, items, past);
    const QString path = place("cut.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY2(before.tagTypes.contains(QStringLiteral("RIFF Info")),
        qPrintable(before.tagTypes.join(QLatin1Char(','))));
    const TagChanges change = removeAll(path);
    QVERIFY(change.infoChunk.has_value());
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QVERIFY(!wrote.problems.isEmpty());
    QVERIFY2(wrote.problems.first().startsWith(
                 QStringLiteral("the APEv2 tag or INFO chunk could not be taken out: ")),
        qPrintable(wrote.problems.first()));
    QCOMPARE(bytesOf(path), fixture);
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });
}

void TagRemoveWholeTagsRound2Test::anApeTagThatShowsNothingIsTakenOutToo()
{
    // R6a. W-WHOLE-OUT, W-UNCHANGED: an MP3 whose APEv2 tag holds no item shows nothing, but the
    // tag is there, so Remove all is a change, and Undo gives the tag back.
    const QByteArray empty = apeTag({});
    const QByteArray fixture = mp3Audio() + empty;
    const QString path = place("f.mp3");
    put(path, fixture);
    QVERIFY(tagsOf(path).tagTypes.contains(QStringLiteral("APEv2")));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(path, removeAll(path));
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QVERIFY(!bytesOf(path).contains("APETAGEX"));
    QVERIFY(!tagsOf(path).tagTypes.contains(QStringLiteral("APEv2")));
    QCOMPARE(undo.undo().failed, QStringList());
    QVERIFY(bytesOf(path).contains(empty));
}

void TagRemoveWholeTagsRound2Test::aWavLeftByRemoveAllHasItsRiffSizeRight_data()
{
    QTest::addColumn<QString>("words");
    QTest::newRow("INFO only") << QStringLiteral("fmt INFO data");
    QTest::newRow("INFO last") << QStringLiteral("fmt data INFO");
    QTest::newRow("INFO and an ID3 chunk") << QStringLiteral("fmt INFO data ID3r");
    QTest::newRow("broadcast, INFO and JUNK") << QStringLiteral("bext fmt INFO data JUNK");
}

void TagRemoveWholeTagsRound2Test::aWavLeftByRemoveAllHasItsRiffSizeRight()
{
    // X2b. W-WHOLE-OUT: the INFO chunk goes "with the RIFF size set": after Remove all, as after
    // Undo, the RIFF size is the file's size less 8.
    QFETCH(QString, words);
    const QString path = place("f.wav");
    put(path, wavOf(words));
    const WriteResult wrote = writeTags(path, removeAll(path));
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    const QByteArray now = bytesOf(path);
    QVERIFY(!now.contains(kInfo()));
    QCOMPARE(qint64(qFromLittleEndian<quint32>(now.constData() + 4)), qint64(now.size()) - 8);
}

void TagRemoveWholeTagsRound2Test::theHiddenWholeTagIsNamed_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("wantKind");
    QTest::addColumn<QStringList>("wantKeys");
    const QStringList three = inCatalogueOrder(
        { QStringLiteral("Title"), QStringLiteral("Artist"), QStringLiteral("Album") });
    QTest::newRow("ID3v2 and APEv2: the APEv2 values are not shown")
        << QStringLiteral("id3Ape") << QStringLiteral("APEv2 tag") << three;
    QTest::newRow("INFO and an ID3 chunk: the INFO values are not shown")
        << QStringLiteral("wav:fmt INFO data ID3r") << QStringLiteral("RIFF INFO chunk")
        << inCatalogueOrder({ QStringLiteral("Title"), QStringLiteral("Artist") });
    QTest::newRow("APEv2 only: shown") << QStringLiteral("apeOnly") << QString() << QStringList();
    QTest::newRow("INFO only: shown") << QStringLiteral("wav:fmt INFO data") << QString() << QStringList();
    QTest::newRow("APEv2 saying what ID3v2 says") << QStringLiteral("id3SameApe") << QString()
                                                  << QStringList();
    QTest::newRow("ID3v2 only") << QStringLiteral("id3Only") << QString() << QStringList();
}

void TagRemoveWholeTagsRound2Test::theHiddenWholeTagIsNamed()
{
    // R-HIDDEN (the owner's ruling, option 2): the APEv2 tag or INFO chunk alone, read as readTags
    // reads, against the file as read. A key is named when its values there are not what is shown.
    QFETCH(QString, kind);
    QFETCH(QString, wantKind);
    QFETCH(QStringList, wantKeys);
    const QByteArray fixture = hiddenShape(kind);
    const QString path = place(kind.startsWith(QLatin1String("wav:")) ? "f.wav" : "f.mp3");
    put(path, fixture);
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QCOMPARE(hidden.has_value(), !wantKind.isEmpty());
    if (hidden) {
        QCOMPARE(hidden->kind, wantKind);
        QCOMPARE(hidden->keys, wantKeys);
    }
    QCOMPARE(bytesOf(path), fixture);
}

QTEST_MAIN(TagRemoveWholeTagsRound2Test)
#include "tst_tagremove_wholetags_round2.moc"
