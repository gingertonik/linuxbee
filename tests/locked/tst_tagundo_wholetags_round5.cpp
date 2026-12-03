// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 5: verify, do not predict. A first write is made only
// when the Undo that would follow it, tried on the copy the save is about to put in place, gives
// back what the file showed and loses no byte outside its tags). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG, round 5). The review of round 4
// (logs/review-fix-un-whole-tag-round4-review.md; shapes j01-j08, k01-k20 in logs/review-uw4/);
// reply sections 93 and 94. Each file is made here byte by byte.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <taglib/commentsframe.h>
#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/textidentificationframe.h>
#include <taglib/wavfile.h>

#include <memory>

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

// ---- ID3v2, read through the tag library ----

// Items in an order the tag library does not keep (it sorts them when it saves).
const QList<QPair<QByteArray, QByteArray>> kApeItems
    = { { "Title", "ape title" }, { "Artist", "ape artist" }, { "Album", "ape album" } };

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

TagChanges changeOf(const QString &how, const QString &path)
{
    TagChanges change;
    if (how == QLatin1String("title")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    } else if (how == QLatin1String("six")) {
        change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
        change.fields.insert(QStringLiteral("Artist"), { QStringLiteral("a new artist") });
        change.fields.insert(QStringLiteral("Comment"), { QStringLiteral("a comment") });
        change.fields.insert(QStringLiteral("Rating"), { QStringLiteral("2.5") });
    } else if (how == QLatin1String("rating")) {
        change.fields.insert(QStringLiteral("Rating"), QStringList());
    } else {
        RemoveOptions all;
        all.allTags = true;
        change = removeTags(tagsOf(path), all);
    }
    return change;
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

QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
}

// A WAV made from a list of words, in order:
//   fmt data INFO        basic.wav's fmt and data chunks; the INFO chunk of kInfo()
//   ID3r                 basic.wav's own ID3 chunk (real frames)
//   junk junkOdd         an `ID3 ` chunk of junk (even; odd, padded); junkOddNoPad: odd, last, no pad
//   id3e id3z id3p       an empty `id3 ` chunk; one holding a size-0 header; padding only
//   id3junk              an `id3 ` chunk of junk
//   JUNK JUNKodd         a JUNK chunk (even; odd, padded)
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

bool refusedStatus(const WriteResult &wrote)
{
    return wrote.status != WriteResult::Status::Ok && wrote.status != WriteResult::Status::Unchanged;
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

// The reviewer's MP3 shapes: j01 a padding-only tag, 16 zero bytes, a real tag, the audio, APEv2;
// j08 a padding-only tag, the first 200 bytes of audio, a real tag, the rest, APEv2; j05 a
// padding-only tag, a real tag, the audio, no APEv2; apeOnly the audio and APEv2 (w02).
QByteArray mp3Of(const QString &kind)
{
    const QByteArray audio = mp3Audio();
    const QByteArray pad = id3Header(256) + QByteArray(256, '\0');
    const QByteArray frame = titleFrame("hidden title");
    const QByteArray real = id3Header(quint32(frame.size())) + frame;
    if (kind == QLatin1String("j01"))
        return pad + QByteArray(16, '\0') + real + audio + apeTag(kApeItems);
    if (kind == QLatin1String("j08"))
        return pad + audio.left(200) + real + audio.mid(200) + apeTag(kApeItems);
    if (kind == QLatin1String("j05"))
        return pad + real + audio;
    return audio + apeTag(kApeItems);
}

QStringList folderHolds(const QString &file)
{
    return QDir(QFileInfo(file).absolutePath())
        .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

}

class TagUndoWholeTagsRound5Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void aShapeTheTrialCatchesIsRefusedOrUndoneWhole_data();
    void aShapeTheTrialCatchesIsRefusedOrUndoneWhole();
    void aBrokenWavWithAnId3ChunkAndInfoIsRefused_data();
    void aBrokenWavWithAnId3ChunkAndInfoIsRefused();
    void aFileWithNothingKeptWholeSavesAsBefore_data();
    void aFileWithNothingKeptWholeSavesAsBefore();
    void twoWritesInOneStepAreUndoneWhole_data();
    void twoWritesInOneStepAreUndoneWhole();
    void theTrialLeavesNothingBehind_data();
    void theTrialLeavesNothingBehind();
    void lostOutsideTheTagsSaysWhatIsNotGivenBack_data();
    void lostOutsideTheTagsSaysWhatIsNotGivenBack();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagUndoWholeTagsRound5Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagUndoWholeTagsRound5Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagUndoWholeTagsRound5Test::aShapeTheTrialCatchesIsRefusedOrUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "j01", "j08" }) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound5Test::aShapeTheTrialCatchesIsRefusedOrUndoneWhole()
{
    // j01, j08: a real ID3v2 tag the tag library finds only once the empty first one is gone. No
    // rule of the first write names them; the trial of the Undo does. Refused byte for byte, or
    // undone with the APEv2 values shown again.
    QFETCH(QString, kind);
    QFETCH(QString, how);
    const QByteArray fixture = mp3Of(kind);
    const QString path = place("j.mp3");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QCOMPARE(before.fields.value(QStringLiteral("Title")), QStringList { QStringLiteral("ape title") });

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    if (wrote.status != WriteResult::Status::Ok) {
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    QVERIFY2(undo.undo().failed.isEmpty(), "the change was made, and its Undo failed");
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsRound5Test::aBrokenWavWithAnId3ChunkAndInfoIsRefused_data()
{
    QTest::addColumn<QString>("words");
    QTest::addColumn<QString>("how");
    const struct {
        const char *name;
        const char *words;
    } shapes[] = {
        { "k18", "fmt INFO ID3r dataTrunc" },
        { "k19", "fmt INFO ID3r dataOddNoPad" },
        { "k20", "fmt ID3r INFO dataTrunc" },
    };
    for (const auto &shape : shapes) {
        for (const char *how : { "title", "remove" })
            QTest::newRow(QByteArray(shape.name).append(", ").append(how).constData())
                << QString::fromLatin1(shape.words) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound5Test::aBrokenWavWithAnId3ChunkAndInfoIsRefused()
{
    // k18-k20, x09 and x10 with a real ID3 chunk: refused at the first write, byte for byte.
    QFETCH(QString, words);
    QFETCH(QString, how);
    const QByteArray fixture = wavOf(words);
    const QString path = place("k.wav");
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    QVERIFY(refusedStatus(wrote));
    QCOMPARE(bytesOf(path), fixture);
}

void TagUndoWholeTagsRound5Test::aFileWithNothingKeptWholeSavesAsBefore_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("k13, x09 with no INFO chunk") << QStringLiteral("k13");
    QTest::newRow("k14, x10 with no INFO chunk") << QStringLiteral("k14");
    QTest::newRow("j05, a tag behind an empty one, no APEv2") << QStringLiteral("j05");
}

void TagUndoWholeTagsRound5Test::aFileWithNothingKeptWholeSavesAsBefore()
{
    // R8: a file with no APEv2 tag and no INFO chunk has nothing kept whole, so no rule of
    // UN-WHOLE-TAG refuses it: a Title edit is saved, as on main.
    QFETCH(QString, kind);
    QString path;
    if (kind == QLatin1String("j05")) {
        path = place("j05.mp3");
        put(path, mp3Of(kind));
    } else {
        path = place("k.wav");
        put(path,
            wavOf(kind == QLatin1String("k13") ? QStringLiteral("fmt dataTrunc")
                                               : QStringLiteral("fmt dataOddNoPad")));
    }
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Title edit"));
    const WriteResult wrote = undo.write(path, changeOf(QStringLiteral("title"), path));
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
}

void TagUndoWholeTagsRound5Test::twoWritesInOneStepAreUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("MP3 with APEv2 only") << QStringLiteral("mp3");
    QTest::newRow("WAV with INFO") << QStringLiteral("wav");
}

void TagUndoWholeTagsRound5Test::twoWritesInOneStepAreUndoneWhole()
{
    // The trial runs at each write, against what the step keeps: the second write is tried
    // against the file before the first.
    QFETCH(QString, kind);
    const bool mp3 = kind == QLatin1String("mp3");
    const QByteArray fixture = mp3 ? mp3Of(QStringLiteral("apeOnly"))
                                   : wavOf(QStringLiteral("fmt INFO data"));
    const QString path = place(mp3 ? "a.mp3" : "a.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("two edits"));
    TagChanges first;
    first.fields.insert(QStringLiteral("Title"), { QStringLiteral("first") });
    QCOMPARE(int(undo.write(path, first).status), int(WriteResult::Status::Ok));
    TagChanges second;
    second.fields.insert(QStringLiteral("Artist"), { QStringLiteral("second") });
    second.fields.insert(QStringLiteral("Title"), { QStringLiteral("second") });
    QCOMPARE(int(undo.write(path, second).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(tagsOf(path).fields, before.fields);
    if (mp3)
        QVERIFY(bytesOf(path).contains(apeTag(kApeItems)));
    else
        QVERIFY(bytesOf(path).contains(kInfo()));
}

void TagUndoWholeTagsRound5Test::theTrialLeavesNothingBehind_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("accepted, WAV with INFO") << QStringLiteral("wav");
    QTest::newRow("refused by the trial, j01") << QStringLiteral("j01");
}

void TagUndoWholeTagsRound5Test::theTrialLeavesNothingBehind()
{
    // The trial's copy sits beside the file under a spare name and is gone when the write ends,
    // made or refused.
    QFETCH(QString, kind);
    const bool wav = kind == QLatin1String("wav");
    const QString path = place(wav ? "a.wav" : "j.mp3");
    put(path, wav ? wavOf(QStringLiteral("fmt INFO data")) : mp3Of(kind));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    (void)undo.write(path, changeOf(QStringLiteral("title"), path));
    undo.end();
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });
}

void TagUndoWholeTagsRound5Test::lostOutsideTheTagsSaysWhatIsNotGivenBack_data()
{
    // `after` is `before` with one change; `kept` is the APEv2 tag or INFO chunk to be given back.
    QTest::addColumn<QString>("kind");
    QTest::addColumn<bool>("lost");
    QTest::newRow("WAV, the same") << QStringLiteral("wav same") << false;
    QTest::newRow("WAV, an ID3 chunk more") << QStringLiteral("wav id3 more") << false;
    QTest::newRow("WAV, an id3 chunk gone") << QStringLiteral("wav id3 gone") << false;
    QTest::newRow("WAV, a JUNK chunk gone") << QStringLiteral("wav junk gone") << true;
    QTest::newRow("WAV, one byte of sound changed") << QStringLiteral("wav sound") << true;
    QTest::newRow("WAV, a chunk Id3 gone (not read as a tag)") << QStringLiteral("wav Id3 gone") << true;
    QTest::newRow("WAV, the INFO chunk not the kept one") << QStringLiteral("wav info") << true;
    QTest::newRow("WAV, an ID3 chunk the tag library never reads gone")
        << QStringLiteral("wav hidden") << true;
    QTest::newRow("WAV, chunks that run past the end") << QStringLiteral("wav broken") << true;
    QTest::newRow("MP3, the same") << QStringLiteral("mp3 same") << false;
    QTest::newRow("MP3, another ID3v2 tag") << QStringLiteral("mp3 id3") << false;
    QTest::newRow("MP3, one byte of sound changed") << QStringLiteral("mp3 sound") << true;
    QTest::newRow("MP3, ten bytes of sound gone") << QStringLiteral("mp3 shorter") << true;
    QTest::newRow("MP3, the APEv2 tag not the kept one") << QStringLiteral("mp3 ape") << true;
}

void TagUndoWholeTagsRound5Test::lostOutsideTheTagsSaysWhatIsNotGivenBack()
{
    QFETCH(QString, kind);
    QFETCH(bool, lost);
    QByteArray before;
    QByteArray after;
    QByteArray kept;
    const char *name = "f.wav";
    if (kind.startsWith(QLatin1String("wav"))) {
        kept = kInfo();
        const QString what = kind.mid(4);
        const QByteArray mixed = chunk("Id3 ", QByteArray("raw bytes"));
        before = wavOf(QStringLiteral("fmt INFO data JUNK id3junk"));
        if (what == QLatin1String("same")) {
            after = before;
        } else if (what == QLatin1String("id3 more")) {
            after = wavOf(QStringLiteral("fmt INFO data JUNK id3junk junk"));
        } else if (what == QLatin1String("id3 gone")) {
            after = wavOf(QStringLiteral("fmt INFO data JUNK"));
        } else if (what == QLatin1String("junk gone")) {
            after = wavOf(QStringLiteral("fmt INFO data id3junk"));
        } else if (what == QLatin1String("sound")) {
            after = before;
            const qsizetype at = after.indexOf("data") + 20;
            after[at] = char(after.at(at) ^ 0x5a);
        } else if (what == QLatin1String("Id3 gone")) {
            before += mixed;
            qToLittleEndian<quint32>(quint32(before.size() - 8), before.data() + 4);
            after = wavOf(QStringLiteral("fmt INFO data JUNK id3junk"));
        } else if (what == QLatin1String("info")) {
            after = wavOf(QStringLiteral("fmt data JUNK id3junk"));
            const qsizetype at = after.indexOf("data");
            after.insert(at, infoWith({ { "INAM", "another title" } }));
            qToLittleEndian<quint32>(quint32(after.size() - 8), after.data() + 4);
        } else if (what == QLatin1String("hidden")) {
            // A chunk whose ID holds a byte below 32: the tag library stops there, and never
            // reads the ID3 chunk behind it, so that chunk is not a tag to it.
            const QByteArray stop = chunk(QByteArray("\x01UNK", 4), QByteArray("stop"));
            before = wavOf(QStringLiteral("fmt INFO data")) + stop + wavParts().at(2);
            qToLittleEndian<quint32>(quint32(before.size() - 8), before.data() + 4);
            after = wavOf(QStringLiteral("fmt INFO data")) + stop;
            qToLittleEndian<quint32>(quint32(after.size() - 8), after.data() + 4);
        } else {
            after = wavOf(QStringLiteral("fmt INFO dataTrunc"));
        }
    } else {
        name = "f.mp3";
        kept = apeTag(kApeItems);
        const QString what = kind.mid(4);
        const QByteArray audio = mp3Audio();
        const QByteArray frame = titleFrame("a title");
        const QByteArray id3 = id3Header(quint32(frame.size())) + frame;
        before = id3 + audio + kept;
        if (what == QLatin1String("same")) {
            after = before;
        } else if (what == QLatin1String("id3")) {
            const QByteArray other = titleFrame("another, longer title");
            after = id3Header(quint32(other.size() + 64)) + other + QByteArray(64, '\0') + audio
                + kept;
        } else if (what == QLatin1String("sound")) {
            QByteArray changed = audio;
            changed[changed.size() / 2] = char(changed.at(changed.size() / 2) ^ 0x5a);
            after = id3 + changed + kept;
        } else if (what == QLatin1String("shorter")) {
            after = id3 + audio.left(audio.size() - 10) + kept;
        } else {
            after = id3 + audio + apeTag({ { "Title", "another" } });
        }
    }
    const QString a = place(name);
    const QString b = place(name);
    put(a, before);
    put(b, after);
    const QString said = tags::lostOutsideTheTags(a, b, kept);
    QCOMPARE(!said.isEmpty(), lost);
    QCOMPARE(bytesOf(a), before);
    QCOMPARE(bytesOf(b), after);
}

QTEST_MAIN(TagUndoWholeTagsRound5Test)
#include "tst_tagundo_wholetags_round5.moc"
