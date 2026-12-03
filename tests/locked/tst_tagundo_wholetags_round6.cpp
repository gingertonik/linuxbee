// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 6: the chunks outside the tags compared as a set, not
// in order, so a broadcast WAV the tag library rewrites in another order is edited and undone; a
// WAV whose Undo would lose or change such a chunk refused by the trial; the trial on the save's
// own copy, through its seam; Undo's own check before its swap). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-WHOLE-TAG round 6). The review of round 5
// (logs/review-fix-un-whole-tag-round5-review.md; shapes q01-q20 in logs/review-uw5/). Each file is
// made here byte by byte.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <fcntl.h>
#include <sys/stat.h>

#include <taglib/commentsframe.h>
#include <taglib/id3v2tag.h>
#include <taglib/mpegfile.h>
#include <taglib/textidentificationframe.h>
#include <taglib/wavfile.h>

#include <memory>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tags/tagwriter_p.h"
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
//   bext bextB bextOdd   a broadcast-wave bext chunk (602 bytes; another; 603, padded)
//   iXML iXMLlatin1      an iXML chunk in UTF-8; one holding a Latin-1 byte
//   fact cue adtl smpl   a fact, a cue, a LIST adtl and a smpl chunk, as editors write them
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
        else if (word == QLatin1String("bext"))
            body += chunk("bext", QByteArray("a recorder's description").leftJustified(602, '\0'));
        else if (word == QLatin1String("bextB"))
            body += chunk("bext", QByteArray("a second description").leftJustified(602, '\0'));
        else if (word == QLatin1String("bextOdd"))
            body += chunk("bext", QByteArray("odd description").leftJustified(603, '\0'));
        else if (word == QLatin1String("iXML"))
            body += chunk("iXML", QByteArray("<?xml version=\"1.0\"?><BWFXML><PROJECT>s\xc3\xa9" "ance</PROJECT></BWFXML>"));
        else if (word == QLatin1String("iXMLlatin1"))
            body += chunk("iXML", QByteArray("<?xml version=\"1.0\"?><BWFXML><PROJECT>s\xe9" "ance</PROJECT></BWFXML>"));
        else if (word == QLatin1String("fact"))
            body += chunk("fact", le32(1000));
        else if (word == QLatin1String("cue"))
            body += chunk("cue ", le32(1) + le32(1) + le32(0) + QByteArray("data") + le32(0) + le32(0) + le32(500));
        else if (word == QLatin1String("adtl"))
            body += chunk("LIST", QByteArray("adtl") + chunk("labl", le32(1) + QByteArray("a marker")));
        else if (word == QLatin1String("smpl"))
            body += chunk("smpl", QByteArray(36, '\0'));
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




QByteArray chunkCalled(const QByteArray &bytes, const QByteArray &id)
{
    for (const Chunk &one : chunks(bytes)) {
        if (one.bytes.left(4) == id)
            return one.bytes;
    }
    return QByteArray();
}

// `bytes` with every chunk called `id` taken out and the RIFF size set.
QByteArray without(const QByteArray &bytes, const QByteArray &id)
{
    QByteArray out = bytes;
    for (;;) {
        const QByteArray one = chunkCalled(out, id);
        if (one.isEmpty())
            break;
        out.remove(out.indexOf(one), one.size());
    }
    qToLittleEndian<quint32>(quint32(out.size() - 8), out.data() + 4);
    return out;
}

QStringList folderHolds(const QString &file)
{
    return QDir(QFileInfo(file).absolutePath())
        .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

}

class TagUndoWholeTagsRound6Test : public QObject {
    Q_OBJECT
private slots:
    void init();

    void aBroadcastWavIsEditedAndUndoneWhole_data();
    void aBroadcastWavIsEditedAndUndoneWhole();
    void aWavWhoseUndoWouldLoseAChunkIsRefused_data();
    void aWavWhoseUndoWouldLoseAChunkIsRefused();
    void theTrialTriesTheSavedCopyAgainstTheOriginal_data();
    void theTrialTriesTheSavedCopyAgainstTheOriginal();
    void anUndoThatWouldLoseWhatTheFileNowHoldsIsNotMade();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagUndoWholeTagsRound6Test::init()
{
    QVERIFY(m_dir.isValid());
}

QString TagUndoWholeTagsRound6Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagUndoWholeTagsRound6Test::aBroadcastWavIsEditedAndUndoneWhole_data()
{
    QTest::addColumn<QString>("words");
    QTest::addColumn<QString>("how");
    const struct {
        const char *name;
        const char *words;
    } shapes[] = {
        { "q01 bext fmt INFO data", "bext fmt INFO data" },
        { "q02 JUNK bext fmt data INFO", "JUNK bext fmt data INFO" },
        { "q03 fmt INFO data iXML", "fmt INFO data iXML" },
        { "q05 fmt iXML INFO data", "fmt iXML INFO data" },
        { "q07 fmt INFO data bext", "fmt INFO data bext" },
        { "q17 fmt fact INFO cue data adtl smpl", "fmt fact INFO cue data adtl smpl" },
        { "q19 bextOdd fmt INFO data", "bextOdd fmt INFO data" },
        { "bext and iXML before data, an ID3 chunk", "bext iXML fmt INFO data ID3r" },
    };
    for (const auto &shape : shapes) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(shape.name).append(", ").append(how).constData())
                << QString::fromLatin1(shape.words) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound6Test::aBroadcastWavIsEditedAndUndoneWhole()
{
    // The tag library takes bext and iXML out at every save and puts them back at the end: their
    // bytes move, none is lost, as on main. The trial compares the chunks outside the tags as a
    // set, so such a file is edited, and its Undo gives back every chunk byte for byte.
    QFETCH(QString, words);
    QFETCH(QString, how);
    const QByteArray fixture = wavOf(words);
    const QString path = place("bwf.wav");
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    QVERIFY2(!refusedStatus(wrote), qPrintable(wrote.problems.join(QLatin1Char('|'))));
    if (wrote.status == WriteResult::Status::Unchanged)
        return;
    QVERIFY2(undo.undo().failed.isEmpty(), "the change was made, and its Undo failed");
    QCOMPARE(tagsOf(path).fields, before.fields);
    const QByteArray now = bytesOf(path);
    for (const Chunk &one : chunks(fixture)) {
        const QByteArray id = one.bytes.left(4);
        if (id == "ID3 " || id == "id3 " || one.id == "LIST/INFO")
            continue;
        QVERIFY2(now.contains(one.bytes), id.constData());
    }
    QVERIFY(now.contains(kInfo()));
}

void TagUndoWholeTagsRound6Test::aWavWhoseUndoWouldLoseAChunkIsRefused_data()
{
    QTest::addColumn<QString>("words");
    QTest::addColumn<QString>("how");
    const struct {
        const char *name;
        const char *words;
    } shapes[] = {
        { "q06 two bext chunks", "fmt bext INFO data bextB" },
        { "q04 iXML holding a Latin-1 byte", "fmt INFO data iXMLlatin1" },
        { "two bext chunks and an ID3 chunk", "fmt bext INFO data bextB ID3r" },
    };
    for (const auto &shape : shapes) {
        for (const char *how : { "title", "remove" })
            QTest::newRow(QByteArray(shape.name).append(", ").append(how).constData())
                << QString::fromLatin1(shape.words) << QString::fromLatin1(how);
    }
}

void TagUndoWholeTagsRound6Test::aWavWhoseUndoWouldLoseAChunkIsRefused()
{
    // The tag library keeps one bext chunk of two, and writes a Latin-1 iXML back otherwise: the
    // Undo would not give them back (main loses them at any save). No rule of the first write names
    // these shapes; the trial refuses them, byte for byte, whether or not the file has an ID3 chunk.
    QFETCH(QString, words);
    QFETCH(QString, how);
    const QByteArray fixture = wavOf(words);
    const QString path = place("w.wav");
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(how, path));
    undo.end();
    QVERIFY(refusedStatus(wrote));
    QVERIFY(!wrote.problems.isEmpty());
    QVERIFY2(wrote.problems.first().startsWith(QStringLiteral("the change is not made: ")),
        qPrintable(wrote.problems.first()));
    QCOMPARE(bytesOf(path), fixture);
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });
}

void TagUndoWholeTagsRound6Test::theTrialTriesTheSavedCopyAgainstTheOriginal_data()
{
    QTest::addColumn<bool>("broken");
    QTest::newRow("the save's copy as the tag library made it") << false;
    QTest::newRow("a save's copy that lost a JUNK chunk") << true;
}

void TagUndoWholeTagsRound6Test::theTrialTriesTheSavedCopyAgainstTheOriginal()
{
    // The seam: tryThePutBack(copy, original, putBack, fieldsBefore, kept). The put-back is tried
    // on the save's copy, never on the original, and what is lost is judged against the original,
    // never against the copy. A copy that lost a chunk the original had is refused.
    QFETCH(bool, broken);
    const QByteArray fixture = wavOf(QStringLiteral("fmt INFO data JUNK"));
    const QString original = place("o.wav");
    put(original, fixture);
    const TrackTags before = tagsOf(original);
    const QString copy = QFileInfo(original).absolutePath() + QStringLiteral("/c.wav");
    put(copy, fixture);
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    QCOMPARE(int(writeTags(copy, change).status), int(WriteResult::Status::Ok));
    if (broken)
        put(copy, without(bytesOf(copy), "JUNK"));
    const QByteArray copyBytes = bytesOf(copy);
    TagChanges back;
    back.fields.insert(QStringLiteral("Title"), before.fields.value(QStringLiteral("Title")));
    back.infoChunk = kInfo();
    back.infoBefore = QByteArrayLiteral("data");
    back.putBack = true;
    const QString said = tryThePutBack(copy, original, back, before.fields, kInfo());
    QCOMPARE(said.isEmpty(), !broken);
    QCOMPARE(bytesOf(original), fixture);
    QCOMPARE(bytesOf(copy), copyBytes);
    QCOMPARE(folderHolds(original), QStringList({ QStringLiteral("c.wav"), QStringLiteral("o.wav") }));
}

void TagUndoWholeTagsRound6Test::anUndoThatWouldLoseWhatTheFileNowHoldsIsNotMade()
{
    // Undo checks its own copy before its swap. After the write, a JUNK chunk of the file becomes a
    // second bext chunk in place, its size and modification time put back, so UN-SAME sees the same
    // file. The tag library would keep one bext of two: Undo is not made, the file is in `failed`
    // with the words, and nothing of it is written.
    QByteArray fixture = wavOf(QStringLiteral("fmt bext INFO data"))
        + chunk("JUNK", QByteArray(602, 'j'));
    qToLittleEndian<quint32>(quint32(fixture.size() - 8), fixture.data() + 4);
    const QString path = place("a.wav");
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Title edit"));
    QCOMPARE(int(undo.write(path, changeOf(QStringLiteral("title"), path)).status),
        int(WriteResult::Status::Ok));
    undo.end();
    struct stat info { };
    QCOMPARE(::stat(QFile::encodeName(path).constData(), &info), 0);
    QByteArray bytes = bytesOf(path);
    const qsizetype at = bytes.indexOf("JUNK");
    QVERIFY(at > 0);
    bytes.replace(at, 4, "bext");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(at));
        QCOMPARE(file.write("bext", 4), qint64(4));
    }
    const struct timespec times[2] = { info.st_atim, info.st_mtim };
    QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0), 0);
    const TagUndo::Outcome back = undo.undo();
    QCOMPARE(back.failed, QStringList { path });
    QCOMPARE(back.restored, QStringList());
    QCOMPARE(bytesOf(path), bytes);
    QCOMPARE(folderHolds(path), QStringList { QFileInfo(path).fileName() });
    QVERIFY(undo.canUndo());
}

QTEST_MAIN(TagUndoWholeTagsRound6Test)
#include "tst_tagundo_wholetags_round6.moc"
