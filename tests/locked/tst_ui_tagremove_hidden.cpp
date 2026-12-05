// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 2: Remove Tags with All tags names, first in its
// confirm, the tags it deletes that linuxBee does not show; the owner's ruling, option 2, 12-03
// 19:19). Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/tag-tools-dialog.md (TT-REMOVE, the warning), tag-reading.md
// (R-HIDDEN). Each file is made here byte by byte.
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/removetagspanel.h"
#include "tagtools/tagtooldialog.h"

using namespace linuxbee;
using namespace linuxbee::ui;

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


QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
}

const QString kAll = QStringLiteral("Remove every tag from %1? The rating and tags that are not in "
                                   "the list go too. Embedded pictures stay. Undo brings them back, "
                                   "until the next tag change or until the program closes.");

EditTarget targetOf(const QString &path, qint64 id)
{
    EditTarget t;
    t.id = id;
    t.path = path;
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    t.tags = readTags(path, o).tags;
    return t;
}

// What Apply asked, with All tags ticked; the answer is no, so nothing is saved.
QStringList askedFor(const QList<EditTarget> &targets, int *saves)
{
    auto *panel = new RemoveTagsPanel;
    TagToolDialog d(panel, targets);
    QCheckBox *all = panel->findChild<QCheckBox *>(QStringLiteral("allTagsBox"));
    if (!all)
        return { QStringLiteral("no allTagsBox") };
    all->setChecked(true);
    d.setSaver([saves](const QString &, const TagChanges &) {
        ++*saves;
        WriteResult r;
        r.status = WriteResult::Status::Ok;
        return r;
    });
    QStringList asked;
    d.setConfirm([&asked](const QString &question) {
        asked.append(question);
        return false;
    });
    if (d.apply())
        asked.append(QStringLiteral("apply said yes"));
    return asked;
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

}

class TagRemoveHiddenTest : public QObject {
    Q_OBJECT
private slots:
    void theConfirmNamesTheHiddenTagsFirst();
    void atMostFiveFilesAreNamed_data();
    void atMostFiveFilesAreNamed();
    void withNothingHiddenTheConfirmIsAsBefore();

private:
    QString file(const char *name, const QByteArray &bytes);
    QTemporaryDir m_dir;
};

QString TagRemoveHiddenTest::file(const char *name, const QByteArray &bytes)
{
    const QString path = m_dir.filePath(QLatin1String(name));
    put(path, bytes);
    return path;
}

void TagRemoveHiddenTest::theConfirmNamesTheHiddenTagsFirst()
{
    const QByteArray frame = titleFrame("id3 title");
    const QByteArray id3 = id3Header(quint32(frame.size())) + frame;
    const QByteArray ape = apeTag({ { "Title", "ape title" }, { "Artist", "ape artist" },
        { "Album", "ape album" } });
    const QList<EditTarget> targets = {
        targetOf(file("a.mp3", id3 + mp3Audio() + ape), 1),
        targetOf(file("b.mp3", mp3Audio() + ape), 2),
        targetOf(file("c.wav", wavOf(QStringLiteral("fmt INFO data ID3r"))), 3),
    };
    int saves = 0;
    const QStringList asked = askedFor(targets, &saves);
    const QString apeKeys = inCatalogueOrder({ QStringLiteral("Title"), QStringLiteral("Artist"),
                                                 QStringLiteral("Album") })
                                .join(QStringLiteral(", "));
    const QString infoKeys = inCatalogueOrder({ QStringLiteral("Title"), QStringLiteral("Artist") })
                                 .join(QStringLiteral(", "));
    QCOMPARE(asked,
        QStringList { QStringLiteral("Remove all also deletes tags linuxBee does not show: "
                                     "a.mp3, its APEv2 tag (%1); c.wav, its RIFF INFO chunk (%2).\n\n")
                              .arg(apeKeys, infoKeys)
            + kAll.arg(QStringLiteral("3 files")) });
    QCOMPARE(saves, 0);
}

void TagRemoveHiddenTest::atMostFiveFilesAreNamed_data()
{
    QTest::addColumn<int>("count");
    QTest::addColumn<QString>("tail");
    QTest::newRow("5 files") << 5 << QString();
    QTest::newRow("6 files") << 6 << QStringLiteral("; and 1 more file");
    QTest::newRow("7 files") << 7 << QStringLiteral("; and 2 more files");
}

void TagRemoveHiddenTest::atMostFiveFilesAreNamed()
{
    QFETCH(int, count);
    QFETCH(QString, tail);
    const QByteArray frame = titleFrame("id3 title");
    const QByteArray bytes = id3Header(quint32(frame.size())) + frame + mp3Audio()
        + apeTag({ { "Artist", "ape artist" } });
    QList<EditTarget> targets;
    QStringList items;
    for (int i = 1; i <= count; ++i) {
        const QByteArray name = QByteArray("n") + QByteArray::number(count) + "-"
            + QByteArray::number(i) + ".mp3";
        targets.append(targetOf(file(name.constData(), bytes), i));
        if (i <= 5)
            items.append(QString::fromLatin1(name) + QStringLiteral(", its APEv2 tag (Artist)"));
    }
    int saves = 0;
    const QStringList asked = askedFor(targets, &saves);
    QCOMPARE(asked,
        QStringList { QStringLiteral("Remove all also deletes tags linuxBee does not show: ")
            + items.join(QStringLiteral("; ")) + tail + QStringLiteral(".\n\n")
            + kAll.arg(QStringLiteral("%1 files").arg(count)) });
}

void TagRemoveHiddenTest::withNothingHiddenTheConfirmIsAsBefore()
{
    const QByteArray ape = apeTag({ { "Title", "ape title" } });
    const QList<EditTarget> targets = {
        targetOf(file("only.mp3", mp3Audio() + ape), 1),
        targetOf(file("only.wav", wavOf(QStringLiteral("fmt INFO data"))), 2),
    };
    int saves = 0;
    QCOMPARE(askedFor(targets, &saves), QStringList { kAll.arg(QStringLiteral("2 files")) });
}

QTEST_MAIN(TagRemoveHiddenTest)
#include "tst_ui_tagremove_hidden.moc"
