// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 4: any shape the first write accepts, every put-back
// of it succeeds; a WAV with INFO whose chunks do not run clean (x09, x10) and an ID3v2 tag standing
// behind an empty one (n07, v04, v15) are refused at the first write; a follower other than an ID3
// chunk gone from the copy is refused (M9)). Written by the planner, not the builder. The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG). The review of round 3
// (logs/review-fix-un-whole-tag-round3-review.md; shapes u01-u10, v, n, y01-y14 in logs/review-uw2/
// and logs/review-uw3/); the planner's sweep, reply section 91. Each shape is made here byte by
// byte, from a list of chunks.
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

// An MP3 with an APEv2 tag whose first ID3v2 tag holds padding only, a real one behind it (n07).
QByteArray hiddenMp3()
{
    QByteArray audio = bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"));
    if (audio.startsWith("ID3")) {
        const auto b = [&](int i) { return quint32(quint8(audio.at(i)) & 0x7f); };
        audio = audio.mid(10 + int((b(6) << 21) | (b(7) << 14) | (b(8) << 7) | b(9)));
    }
    if (audio.size() >= 128 && audio.mid(audio.size() - 128, 3) == "TAG")
        audio.chop(128);
    const QByteArray real = titleFrame("hidden title");
    return id3Header(32) + QByteArray(32, '\0') + id3Header(quint32(real.size())) + real + audio
        + apeTag(kApeItems);
}

}

class TagUndoWholeTagsRound4Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void everyShapeTheFirstWriteAcceptsIsUndoneWhole_data();
    void everyShapeTheFirstWriteAcceptsIsUndoneWhole();
    void aTagBehindAnEmptyOneIsRefusedAtTheFirstWrite_data();
    void aTagBehindAnEmptyOneIsRefusedAtTheFirstWrite();
    void aRealTagFirstWithJunkBehindIsUndoneWhole();
    void putInfoChunkRefusesWhereAFollowerNotAnId3ChunkIsGone();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagUndoWholeTagsRound4Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagUndoWholeTagsRound4Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagUndoWholeTagsRound4Test::everyShapeTheFirstWriteAcceptsIsUndoneWhole_data()
{
    QTest::addColumn<QString>("words");
    QTest::addColumn<bool>("accepted");
    QTest::addColumn<QString>("how");
    const struct {
        const char *name;
        const char *words;
        bool accepted;
    } shapes[] = {
        { "y01", "fmt INFO data junkOdd", true },
        { "y02", "fmt INFO data junkOddNoPad", false },
        { "y03", "fmt INFO data junk", true },
        { "y04", "fmt INFO data id3e", true },
        { "y05", "fmt INFO data id3z", true },
        { "y06", "fmt INFO data +3", true },
        { "y07", "fmt INFO data riff+40", true },
        { "y08", "fmt INFO data riff-40", true },
        { "y09", "fmt JUNKodd INFO data", true },
        { "y10", "junk fmt INFO data", true },
        { "y11", "fmt INFO dataOdd", true },
        { "y12", "fmt INFO junk data id3junk", true },
        { "y13", "fmt INFO data", true },
        { "y14", "fmt data JUNKodd INFO", true },
        { "u02", "fmt INFO ID3r data +3", true },
        { "u03", "fmt INFO junk data +3", true },
        { "u04", "fmt INFO JUNK data +3", true },
        { "u05", "fmt INFO data ID3r +3", true },
        { "u06", "fmt JUNK INFO data +3", true },
        { "u07", "fmt INFO data JUNK +3", true },
        { "u08", "fmt data INFO +3", true },
        { "u09", "fmt INFO data junk +3", true },
        { "u10", "fmt INFO data riff+2", true },
        { "v03", "fmt INFO junk JUNK data", true },
        { "v07", "fmt INFO data id3p", true },
        { "v11", "fmt INFO junk JUNK data +3", true },
        { "x09", "fmt INFO dataTrunc", false },
        { "x10", "fmt INFO dataOddNoPad", false },
    };
    for (const auto &shape : shapes) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(shape.name).append(", ").append(how).constData())
                << QString::fromLatin1(shape.words) << shape.accepted << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound4Test::everyShapeTheFirstWriteAcceptsIsUndoneWhole()
{
    // The rule of the sweep: a shape the first write accepts is undone whole, in every mode; a
    // shape it refuses is left byte for byte. Each shape says which it is, so refusing all is red.
    QFETCH(QString, words);
    QFETCH(bool, accepted);
    QFETCH(QString, how);
    const QByteArray fixture = wavOf(words);
    const QString path = place("s.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY(!before.fields.isEmpty());

    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    if (!accepted) {
        QVERIFY2(wrote.status != WriteResult::Status::Ok, "a shape to be refused was written");
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    QVERIFY2(!refusedStatus(wrote), qPrintable(wrote.problems.join(QLatin1Char('|'))));
    if (wrote.status == WriteResult::Status::Unchanged) {
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    const TagUndo::Outcome back = undo.undo();
    QVERIFY2(back.failed.isEmpty(), "the change was made, and its Undo failed");
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
    QVERIFY2(bytesOf(path).contains(kInfo()), "the INFO chunk is not as it was");
}

void TagUndoWholeTagsRound4Test::aTagBehindAnEmptyOneIsRefusedAtTheFirstWrite_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "n07", "v04", "v15" }) {
        for (const char *how : { "title", "remove" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound4Test::aTagBehindAnEmptyOneIsRefusedAtTheFirstWrite()
{
    // n07, v04, v15: the first ID3v2 tag or ID3 chunk is empty or junk, so the file would be judged
    // to have had none, and Undo would take the real one behind it out too. Refused, byte for byte.
    QFETCH(QString, kind);
    QFETCH(QString, how);
    const QByteArray real = wavParts().at(2);
    QByteArray fixture;
    QString path;
    if (kind == QLatin1String("n07")) {
        fixture = hiddenMp3();
        path = place("n07.mp3");
    } else {
        fixture = wavOf(kind == QLatin1String("v04") ? QStringLiteral("fmt INFO data junk")
                                                     : QStringLiteral("fmt INFO data id3p"));
        fixture += real;
        qToLittleEndian<quint32>(quint32(fixture.size() - 8), fixture.data() + 4);
        path = place("v.wav");
    }
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    QVERIFY(refusedStatus(wrote));
    QCOMPARE(bytesOf(path), fixture);
    QVERIFY(!undo.canUndo());
}

void TagUndoWholeTagsRound4Test::aRealTagFirstWithJunkBehindIsUndoneWhole()
{
    // v05, the control: the real ID3 chunk first, junk behind it. Not refused; undone whole.
    const QByteArray fixture = wavOf(QStringLiteral("fmt INFO data ID3r junk"));
    const QString path = place("v05.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    QCOMPARE(int(undo.write(path, changeOf(QStringLiteral("title"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo().failed, QStringList());
    QCOMPARE(tagsOf(path).fields, before.fields);
}

void TagUndoWholeTagsRound4Test::putInfoChunkRefusesWhereAFollowerNotAnId3ChunkIsGone()
{
    // M9: the end is INFO's place only when the follower that is gone was an ID3 chunk (y12). A
    // JUNK follower gone from the copy is refused, and the copy is left as it was.
    const QByteArray copy = wavOf(QStringLiteral("fmt data"));
    const QString path = place("copy.wav");
    put(path, copy);
    QVERIFY(!tags::putInfoChunk(path, kInfo(), QByteArrayLiteral("JUNK")).isEmpty());
    QCOMPARE(bytesOf(path), copy);
}

QTEST_MAIN(TagUndoWholeTagsRound4Test)
#include "tst_tagundo_wholetags_round4.moc"
