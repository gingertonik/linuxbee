// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE: Remove Tags with All tags takes out an MP3's APEv2 tag and
// a WAV's RIFF INFO chunk whole, and Undo gives them back; the owner's ruling (a), 12-02). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tagging-tools.md (G-REMOVE, REMOVE-WHOLE), tag-writing.md
// (W-WHOLE-OUT), tag-undo.md (UN-WHOLE-TAG). Note 37, item 4 of 12-03 17:11: on main, Remove all on
// a WAV whose only tag is its INFO chunk is Ok and changes nothing. Each file is made here byte by
// byte.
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


// An ID3v1 tag holding a title.
QByteArray id3v1(const QByteArray &title)
{
    QByteArray out = QByteArray("TAG") + title.leftJustified(30, '\0', true) + QByteArray(95, '\0');
    out[127] = char(0xff);
    return out;
}

// MP3 shapes: apeOnly the audio and APEv2; id3Ape an ID3v2 tag, the audio, APEv2; apeV1 the audio,
// APEv2, ID3v1; twoApe the audio and two APEv2 tags; id3Only an ID3v2 tag and the audio.
QByteArray mp3Of(const QString &kind)
{
    QByteArray audio = mp3Audio();
    const QByteArray frame = titleFrame("id3 title");
    const QByteArray real = id3Header(quint32(frame.size())) + frame;
    if (kind == QLatin1String("id3Ape"))
        return real + audio + apeTag(kApeItems);
    if (kind == QLatin1String("apeV1"))
        return audio + apeTag(kApeItems) + id3v1("v1 title");
    if (kind == QLatin1String("twoApe"))
        return audio + apeTag({ { "Comment", "first ape" } }) + apeTag(kApeItems);
    if (kind == QLatin1String("id3Only"))
        return real + audio;
    return audio + apeTag(kApeItems);
}

QByteArray fileOf(const QString &kind)
{
    return kind.startsWith(QLatin1String("wav:")) ? wavOf(kind.mid(4)) : mp3Of(kind);
}

TagChanges removeAll(const QString &path)
{
    RemoveOptions all;
    all.allTags = true;
    return removeTags(tagsOf(path), all);
}

bool showsNothing(const TrackTags &tags)
{
    for (const QStringList &values : tags.fields) {
        if (!values.isEmpty())
            return false;
    }
    for (const QStringList &values : tags.other) {
        if (!values.isEmpty())
            return false;
    }
    return true;
}

TrackTags tagsWith(const char *format, const QStringList &types)
{
    TrackTags t;
    t.format = QString::fromLatin1(format);
    t.tagTypes = types;
    t.fields.insert(QStringLiteral("Title"), { QStringLiteral("a title") });
    return t;
}

QStringList folderHolds(const QString &file)
{
    return QDir(QFileInfo(file).absolutePath())
        .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

}

class TagRemoveWholeTagsTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void removeAllAsksForTheWholeTagsToGo();
    void removeAllTakesTheWholeTagsOutAndUndoGivesThemBack_data();
    void removeAllTakesTheWholeTagsOutAndUndoGivesThemBack();
    void anInfoChunkThatShowsNothingIsTakenOutToo();
    void aWholeTagThatCannotBeTakenOutIsRefused();
    void aWholeTagIsWrittenOnlyByUndo_data();
    void aWholeTagIsWrittenOnlyByUndo();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagRemoveWholeTagsTest::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagRemoveWholeTagsTest::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagRemoveWholeTagsTest::removeAllAsksForTheWholeTagsToGo()
{
    // G-REMOVE, REMOVE-WHOLE: tagTypes is asked, as for the rating frames.
    RemoveOptions all;
    all.allTags = true;
    const QString v24 = QStringLiteral("ID3v2.4");
    const QString ape = QStringLiteral("APEv2");
    const QString info = QStringLiteral("RIFF Info");

    TagChanges c = removeTags(tagsWith("mp3", { v24, ape }), all);
    QVERIFY(c.apeTag.has_value());
    QVERIFY(c.apeTag->isEmpty());
    QVERIFY(!c.infoChunk.has_value());
    QVERIFY(!c.putBack);

    c = removeTags(tagsWith("wav", { v24, info }), all);
    QVERIFY(c.infoChunk.has_value());
    QVERIFY(c.infoChunk->isEmpty());
    QVERIFY(c.infoBefore.isEmpty());
    QVERIFY(!c.apeTag.has_value());

    // No such tag named, another kind of file, or fields only: no request.
    QVERIFY(!removeTags(tagsWith("mp3", { v24 }), all).apeTag.has_value());
    QVERIFY(!removeTags(tagsWith("wav", { v24 }), all).infoChunk.has_value());
    c = removeTags(tagsWith("wv", { ape }), all);
    QVERIFY(!c.apeTag.has_value() && !c.infoChunk.has_value());
    RemoveOptions title;
    title.fields = { QStringLiteral("Title") };
    c = removeTags(tagsWith("mp3", { v24, ape }), title);
    QVERIFY(!c.apeTag.has_value());
    c = removeTags(tagsWith("wav", { info }), title);
    QVERIFY(!c.infoChunk.has_value());

    // A track with no tag at all still gets an empty change.
    TrackTags bare;
    bare.format = QStringLiteral("mp3");
    QVERIFY(removeTags(bare, all).isEmpty());
}

void TagRemoveWholeTagsTest::removeAllTakesTheWholeTagsOutAndUndoGivesThemBack_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("MP3, APEv2 only") << QStringLiteral("apeOnly");
    QTest::newRow("MP3, ID3v2 and APEv2") << QStringLiteral("id3Ape");
    QTest::newRow("MP3, APEv2 and ID3v1") << QStringLiteral("apeV1");
    QTest::newRow("WAV, INFO only (note 37, item 4)") << QStringLiteral("wav:fmt INFO data");
    QTest::newRow("WAV, INFO last") << QStringLiteral("wav:fmt data INFO");
    QTest::newRow("WAV, INFO and an ID3 chunk") << QStringLiteral("wav:fmt INFO data ID3r");
    QTest::newRow("WAV, broadcast, INFO and JUNK") << QStringLiteral("wav:bext fmt INFO data JUNK");
}

void TagRemoveWholeTagsTest::removeAllTakesTheWholeTagsOutAndUndoGivesThemBack()
{
    QFETCH(QString, kind);
    const bool wav = kind.startsWith(QLatin1String("wav:"));
    const QByteArray fixture = fileOf(kind);
    const QString path = place(wav ? "f.wav" : "f.mp3");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY(!showsNothing(before));
    QVERIFY(before.tagTypes.contains(wav ? QStringLiteral("RIFF Info") : QStringLiteral("APEv2")));

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(path, removeAll(path));
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QVERIFY2(wrote.problems.isEmpty(), qPrintable(wrote.problems.join(QLatin1Char('|'))));

    // Taken out: nothing shows, the tag library names no such tag, and its bytes are gone.
    const QByteArray removed = bytesOf(path);
    QVERIFY(removed != fixture);
    const TrackTags after = tagsOf(path);
    QVERIFY(showsNothing(after));
    QVERIFY(!after.tagTypes.contains(QStringLiteral("APEv2")));
    QVERIFY(!after.tagTypes.contains(QStringLiteral("RIFF Info")));
    QVERIFY(!removed.contains("APETAGEX"));
    QVERIFY(!removed.contains(kInfo()));
    for (const Chunk &one : chunks(fixture)) {
        const QByteArray id = one.bytes.left(4);
        if (id == "ID3 " || id == "id3 " || one.id == "LIST/INFO")
            continue;
        QVERIFY2(removed.contains(one.bytes), id.constData());
    }
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });

    // Undo gives the whole tag back, and what the file showed.
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList());
    QCOMPARE(back.restored, QStringList { path });
    QCOMPARE(tagsOf(path).fields, before.fields);
    const QByteArray now = bytesOf(path);
    QVERIFY(now.contains(wav ? kInfo() : apeTag(kApeItems)));
    for (const Chunk &one : chunks(fixture)) {
        const QByteArray id = one.bytes.left(4);
        if (id == "ID3 " || id == "id3 ")
            continue;
        QVERIFY2(now.contains(one.bytes), id.constData());
    }
    // A WAV whose only tag is its INFO chunk comes back byte for byte. (An MP3 does not: the
    // put-back writes an ID3v1 tag, W-ID3V1.)
    if (kind == QLatin1String("wav:fmt INFO data") || kind == QLatin1String("wav:fmt data INFO"))
        QCOMPARE(now, fixture);
}

void TagRemoveWholeTagsTest::anInfoChunkThatShowsNothingIsTakenOutToo()
{
    // W-WHOLE-OUT, W-UNCHANGED: a WAV whose INFO chunk holds no item shows nothing, but the chunk is
    // there, so Remove all is a change, and Undo gives the chunk back.
    const QByteArray empty = infoWith({});
    QByteArray fixture = wavOf(QStringLiteral("fmt data")) + empty;
    qToLittleEndian<quint32>(quint32(fixture.size() - 8), fixture.data() + 4);
    const QString path = place("f.wav");
    put(path, fixture);
    QVERIFY(tagsOf(path).tagTypes.contains(QStringLiteral("RIFF Info")));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(path, removeAll(path));
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QVERIFY(!bytesOf(path).contains(empty));
    QVERIFY(!tagsOf(path).tagTypes.contains(QStringLiteral("RIFF Info")));
    QCOMPARE(undo.undo().failed, QStringList());
    QVERIFY(bytesOf(path).contains(empty));
}

void TagRemoveWholeTagsTest::aWholeTagThatCannotBeTakenOutIsRefused()
{
    // W-WHOLE-OUT: with a second APEv2 tag behind the first, taking one out leaves the other. The
    // change is Failed with words, and the file is as it was.
    const QByteArray fixture = mp3Of(QStringLiteral("twoApe"));
    const QString path = place("f.mp3");
    put(path, fixture);
    const WriteResult wrote = writeTags(path, removeAll(path));
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QVERIFY(!wrote.problems.isEmpty());
    QVERIFY2(wrote.problems.first().startsWith(
                 QStringLiteral("the APEv2 tag or INFO chunk could not be taken out: ")),
        qPrintable(wrote.problems.first()));
    QCOMPARE(bytesOf(path), fixture);
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });
}

void TagRemoveWholeTagsTest::aWholeTagIsWrittenOnlyByUndo_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("an APEv2 tag into an MP3") << QStringLiteral("id3Only");
    QTest::newRow("an INFO chunk into a WAV") << QStringLiteral("wav:fmt data ID3r");
}

void TagRemoveWholeTagsTest::aWholeTagIsWrittenOnlyByUndo()
{
    // W-WHOLE-OUT: outside a put-back, bytes other than none refuse the change.
    QFETCH(QString, kind);
    const bool wav = kind.startsWith(QLatin1String("wav:"));
    const QByteArray fixture = fileOf(kind);
    const QString path = place(wav ? "f.wav" : "f.mp3");
    put(path, fixture);
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    if (wav)
        change.infoChunk = kInfo();
    else
        change.apeTag = apeTag(kApeItems);
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    QCOMPARE(wrote.problems,
        QStringList { QStringLiteral("a whole APEv2 tag or INFO chunk is written only by Undo") });
    QCOMPARE(bytesOf(path), fixture);
}

QTEST_MAIN(TagRemoveWholeTagsTest)
#include "tst_tagremove_wholetags.moc"
