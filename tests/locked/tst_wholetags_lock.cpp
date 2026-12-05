// LOCKED ACCEPTANCE TEST (LOCK-WHOLE: the locks and small rules left by the reviews of UN-WHOLE-TAG
// round 6 and REMOVE-WHOLE rounds 1-4: the order of the chunks other than bext and iXML; two
// byte-equal chunks; the APEv2 items the tag library does not read; a tag of pictures only kept in
// its own form; Undo's own words in its outcome). Written by the planner, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (LOCK-WHOLE, Outcome words), tag-reading.md (R-HIDDEN,
// LOCK-WHOLE), tag-writing.md (W-WHOLE-OUT, LOCK-WHOLE). Each file is made here byte by byte.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <QFileInfo>
#include <tuple>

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




QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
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

// An APEv2 tag with a footer only (no header), as older writers leave it.
QByteArray apeFooterOnly(const QList<std::tuple<quint32, QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &[flags, key, value] : items)
        body += le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
    return body + QByteArray("APETAGEX") + le32(2000) + le32(quint32(body.size() + 32))
        + le32(quint32(items.size())) + le32(0u) + QByteArray(8, '\0');
}

WriteResult removeAllFrom(const QString &path)
{
    RemoveOptions all;
    all.allTags = true;
    return writeTags(path, removeTags(readTags(path).tags, all));
}

}

class WholeTagsLockTest : public QObject {
    Q_OBJECT
private slots:
    void init();

    void theChunksOtherThanBextAndIxmlKeepTheirOrder_data();
    void theChunksOtherThanBextAndIxmlKeepTheirOrder();
    void aChunkOfTheFileAfterIsMatchedOnce();
    void twoByteEqualBextChunksAreRefused();
    void apeItemsTheTagLibraryDoesNotReadAreCounted_data();
    void apeItemsTheTagLibraryDoesNotReadAreCounted();
    void aTagOfPicturesOnlyIsKeptInItsOwnForm();
    void undoSaysWhyAFileWasNotPutBack();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void WholeTagsLockTest::init()
{
    QVERIFY(m_dir.isValid());
}

QString WholeTagsLockTest::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void WholeTagsLockTest::theChunksOtherThanBextAndIxmlKeepTheirOrder_data()
{
    QTest::addColumn<QString>("before");
    QTest::addColumn<QString>("after");
    QTest::addColumn<QString>("words");
    const QString order = QStringLiteral("the chunks outside the tags are not in their order");
    QTest::newRow("JUNK moved before data") << QStringLiteral("fmt INFO data JUNK")
                                            << QStringLiteral("fmt INFO JUNK data") << order;
    QTest::newRow("bext moved to the end: as the tag library saves")
        << QStringLiteral("bext fmt INFO data") << QStringLiteral("fmt INFO data bext") << QString();
    QTest::newRow("iXML moved to the end, JUNK in its place")
        << QStringLiteral("fmt iXML INFO data JUNK") << QStringLiteral("fmt INFO data JUNK iXML")
        << QString();
}

void WholeTagsLockTest::theChunksOtherThanBextAndIxmlKeepTheirOrder()
{
    // LOCK-WHOLE (the review of UN-WHOLE-TAG round 6, item 1): the seam, on a crafted copy.
    QFETCH(QString, before);
    QFETCH(QString, after);
    QFETCH(QString, words);
    const QString a = place("a.wav");
    put(a, wavOf(before));
    const QString b = QFileInfo(a).absolutePath() + QStringLiteral("/b.wav");
    put(b, wavOf(after));
    QCOMPARE(tags::lostOutsideTheTags(a, b, kInfo()), words);
}

void WholeTagsLockTest::aChunkOfTheFileAfterIsMatchedOnce()
{
    // M1: two byte-equal JUNK chunks before; after, one of them and a JUNK of the same size and
    // other bytes. The count is equal, and one chunk before is not given back.
    const QString a = place("a.wav");
    put(a, wavOf(QStringLiteral("fmt INFO data JUNK JUNK")));
    QByteArray after = wavOf(QStringLiteral("fmt INFO data JUNK JUNK"));
    const qsizetype last = after.lastIndexOf("JUNK");
    after.replace(last + 8, 4, "wxyz");
    const QString b = QFileInfo(a).absolutePath() + QStringLiteral("/b.wav");
    put(b, after);
    const QString lost = tags::lostOutsideTheTags(a, b, kInfo());
    QVERIFY2(lost.startsWith(QStringLiteral("the chunk JUNK ")), qPrintable(lost));
}

void WholeTagsLockTest::twoByteEqualBextChunksAreRefused()
{
    // M1b (r09, s17): the tag library keeps one of two byte-equal bext chunks; the edit is refused
    // by the trial, and the file is as it was.
    const QByteArray fixture = wavOf(QStringLiteral("fmt bext bext INFO data"));
    const QString path = place("w.wav");
    put(path, fixture);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    const WriteResult wrote = undo.write(path, changeOf(QStringLiteral("title"), path));
    undo.end();
    QVERIFY(refusedStatus(wrote));
    QCOMPARE(bytesOf(path), fixture);
}

void WholeTagsLockTest::apeItemsTheTagLibraryDoesNotReadAreCounted_data()
{
    QTest::addColumn<QByteArray>("ape");
    QTest::addColumn<int>("unread");
    QTest::newRow("keys TAG and mp+ (refused by the tag library)")
        << apeTagOf({ { 0u, "Title", "ape title" }, { 0u, "TAG", "x" }, { 0u, "mp+", "y" } }) << 2;
    QTest::newRow("Artist, then ARTIST: the first is not read")
        << apeTagOf({ { 0u, "Artist", "first" }, { 0u, "ARTIST", "second" } }) << 1;
    QList<std::tuple<quint32, QByteArray, QByteArray>> many;
    for (int i = 0; i < 50001; ++i)
        many.append({ 0u, QByteArray("K") + QByteArray::number(i).rightJustified(5, '0'), "v" });
    QTest::newRow("50,001 items: the last is not read") << apeTagOf(many) << 1;
}

void WholeTagsLockTest::apeItemsTheTagLibraryDoesNotReadAreCounted()
{
    // R-HIDDEN, LOCK-WHOLE: as the tag library (2.3.2) reads an APEv2 tag.
    QFETCH(QByteArray, ape);
    QFETCH(int, unread);
    const QString path = place("f.mp3");
    put(path, id3Of(titleFrame("id3 title")) + mp3Audio() + ape);
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->unread, unread);
}

void WholeTagsLockTest::aTagOfPicturesOnlyIsKeptInItsOwnForm()
{
    // W-WHOLE-OUT, LOCK-WHOLE (the review of REMOVE-WHOLE round 3, item 5): an MP3 whose APEv2 tag,
    // with no header, holds only cover art. Remove all wants it as it is: Unchanged.
    const QByteArray fixture = mp3Audio() + apeFooterOnly({ { 2u, "Cover Art (Front)", coverValue() } });
    const QString path = place("f.mp3");
    put(path, fixture);
    QCOMPARE(readTags(path).tags.pictures.size(), 1);
    const WriteResult wrote = removeAllFrom(path);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Unchanged));
    QCOMPARE(bytesOf(path), fixture);
}

void WholeTagsLockTest::undoSaysWhyAFileWasNotPutBack()
{
    // UN-KEEP, Outcome words: the file changed in place after the write (a JUNK chunk made a second
    // bext, size and time put back); Undo's own check refuses, and the outcome keeps its words. A
    // file that failed with none (marked read-only) has no entry.
    QByteArray fixture = wavOf(QStringLiteral("fmt bext INFO data")) + chunk("JUNK", QByteArray(602, 'j'));
    qToLittleEndian<quint32>(quint32(fixture.size() - 8), fixture.data() + 4);
    const QString path = place("a.wav");
    put(path, fixture);
    const QString other = place("b.wav");
    put(other, wavOf(QStringLiteral("fmt INFO data")));
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a Title edit"));
    for (const QString &p : { path, other })
        QCOMPARE(int(undo.write(p, changeOf(QStringLiteral("title"), p)).status), int(WriteResult::Status::Ok));
    undo.end();
    struct stat info { };
    QCOMPARE(::stat(QFile::encodeName(path).constData(), &info), 0);
    const qsizetype at = bytesOf(path).indexOf("JUNK");
    QVERIFY(at > 0);
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(at));
        QCOMPARE(file.write("bext", 4), qint64(4));
    }
    const struct timespec times[2] = { info.st_atim, info.st_mtim };
    QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0), 0);
    QVERIFY(QFile::setPermissions(other, QFile::ReadOwner));
    const TagUndo::Outcome back = undo.undo();
    QFile::setPermissions(other, QFile::ReadOwner | QFile::WriteOwner);
    QCOMPARE(back.failed, QStringList({ path, other }));
    QCOMPARE(back.reasons.keys(), QStringList { path });
    QVERIFY2(back.reasons.value(path).startsWith(QStringLiteral("Undo is not made: ")),
        qPrintable(back.reasons.value(path)));
}

QTEST_MAIN(WholeTagsLockTest)
#include "tst_wholetags_lock.moc"
