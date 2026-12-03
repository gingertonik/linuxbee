// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 5): the reviewer of round 4's proposed test
// (logs/review-uw4/proposed/tst_rvuw4_hostile.cpp), taken as it was written; only its file name
// is the planner's. The builder never edits it.
// Reviewer's proposed test (rvuw4), not locked. UN-WHOLE-TAG round 4: the sweep's rule, "any shape
// the first write accepts, every put-back of it succeeds", on WAVs whose chunks the tag library
// does not walk as wholetags walks them. TagLib 2.3.2 (rifffile.cpp, RIFF::File::read) stops at the
// first chunk whose ID is not four characters from 32 to 127, reads an odd chunk's non-zero pad
// byte as the next chunk's start unless a valid ID follows it, and saves a new chunk right after
// the last chunk it read. It reads an ID3v2 tag only from a chunk named `ID3 ` or `id3 `.
// A write the step keeps is either refused before anything is written (the file byte for byte as
// it was), or its Undo does not fail, gives back what the reader showed and every INFO value, and
// keeps a chunk the tag library never read (main keeps it: its save does not touch it).
//
// Rows (each fixture made byte by byte from basic.wav, whose chunks are fmt, data, id3):
//   oddPadBad       fmt, LIST/INFO, data of odd size with a non-zero pad byte, a chunk named
//                   01 02 03 04 (k01: on the branch, the change is made and Undo fails)
//   oddPadBadId3    oddPadBad, then the ID3 chunk (k02)
//   nulThenId3      fmt, LIST/INFO, data, a chunk named NUL x4, the ID3 chunk the tag library
//                   cannot reach (k03: the branch's Undo takes it out; main keeps it)
//   mixedCaseId3    fmt, LIST/INFO, data, the ID3 tag in a chunk named `Id3 ` (k07: the same)
//   oddPadJunk      fmt, LIST/INFO, odd data with a non-zero pad byte, JUNK (the control: the
//                   tag library resyncs on a valid ID)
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

QByteArray infoBody()
{
    const auto sub = [](const QByteArray &id, QByteArray value) {
        value += '\0';
        QByteArray out = id + le32(quint32(value.size())) + value;
        if (value.size() & 1)
            out += '\0';
        return out;
    };
    return QByteArray("INFO") + sub("INAM", "info title") + sub("IART", "info artist!");
}

QList<QByteArray> chunksOf(const QByteArray &bytes)
{
    QList<QByteArray> out;
    qsizetype at = 12;
    while (at + 8 <= bytes.size()) {
        const quint32 n = qFromLittleEndian<quint32>(bytes.constData() + at + 4);
        const qsizetype span = 8 + qsizetype(n) + qsizetype(n & 1u);
        out.append(bytes.mid(at, span));
        at += span;
    }
    return out;
}

QByteArray riff(const QByteArray &body)
{
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

TagChanges changeFor(const QString &how, const QString &path)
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

}

class Rvuw4HostileTest : public QObject {
    Q_OBJECT
private slots:
    void aWriteIsRefusedWholeOrUndoneWhole_data();
    void aWriteIsRefusedWholeOrUndoneWhole();

private:
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void Rvuw4HostileTest::aWriteIsRefusedWholeOrUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "oddPadBad", "oddPadBadId3", "nulThenId3", "mixedCaseId3", "oddPadJunk" }) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void Rvuw4HostileTest::aWriteIsRefusedWholeOrUndoneWhole()
{
    QFETCH(QString, kind);
    QFETCH(QString, how);
    QVERIFY(m_dir.isValid());
    const QString data = QStringLiteral(LINUXBEE_TEST_DATA "/tags/");
    const QList<QByteArray> parts = chunksOf(bytesOf(data + QStringLiteral("basic.wav")));
    QCOMPARE(parts.size(), 3); // fmt, data, id3
    QVERIFY(parts.at(1).startsWith("data"));
    QVERIFY(parts.at(2).toUpper().startsWith("ID3 "));
    const QByteArray info = infoBody();
    const QByteArray list = QByteArray("LIST") + le32(quint32(info.size())) + info;
    // The data chunk with an odd size and a non-zero pad byte.
    const quint32 n = qFromLittleEndian<quint32>(parts.at(1).constData() + 4);
    QByteArray samples = parts.at(1).mid(8, qsizetype(n));
    if ((samples.size() & 1) == 0)
        samples.chop(1);
    const QByteArray oddData = QByteArray("data") + le32(quint32(samples.size())) + samples + '\xff';
    const QByteArray bad = QByteArray("\x01\x02\x03\x04", 4) + le32(4) + "bad!";
    const QByteArray nul = QByteArray(4, '\0') + le32(8) + QByteArray(8, '\0');
    const QByteArray junk = QByteArray("JUNK") + le32(20) + "some junk chunk data";
    const QByteArray id3 = parts.at(2);
    const QByteArray mixed = QByteArray("Id3 ") + id3.mid(4);
    QByteArray body;
    QByteArray hidden; // a chunk the tag library never reads, which main keeps byte for byte
    if (kind == QLatin1String("oddPadBad")) {
        body = parts.at(0) + list + oddData + bad;
    } else if (kind == QLatin1String("oddPadBadId3")) {
        body = parts.at(0) + list + oddData + bad + id3;
        hidden = id3;
    } else if (kind == QLatin1String("nulThenId3")) {
        body = parts.at(0) + list + parts.at(1) + nul + id3;
        hidden = id3;
    } else if (kind == QLatin1String("mixedCaseId3")) {
        body = parts.at(0) + list + parts.at(1) + mixed;
        hidden = mixed;
    } else {
        body = parts.at(0) + list + oddData + junk;
    }
    const QByteArray fixture = riff(body);
    const QString path = m_dir.filePath(QStringLiteral("w%1.wav").arg(++m_counter));
    put(path, fixture);
    const TrackTags before = tagsOf(path);
    QVERIFY(!before.fields.isEmpty());

    TagUndo undo(m_dir.filePath(QStringLiteral("u%1").arg(m_counter)));
    undo.begin(QStringLiteral("hostile"));
    const WriteResult w = undo.write(path, changeFor(how, path));
    undo.end();
    if (w.status != WriteResult::Status::Ok) {
        // Refused (or nothing to do): the file is as it was.
        QCOMPARE(bytesOf(path), fixture);
        return;
    }
    const TagUndo::Outcome o = undo.undo();
    QVERIFY2(o.failed.isEmpty(), "the change was made, and its Undo failed");
    const TrackTags after = tagsOf(path);
    QCOMPARE(after.fields, before.fields);
    QCOMPARE(after.other, before.other);
    const QByteArray now = bytesOf(path);
    QVERIFY2(now.contains("info title"), "the INFO chunk was taken out");
    if (!hidden.isEmpty())
        QVERIFY2(now.contains(hidden), "a chunk the tag library never read was taken out");
}

QTEST_GUILESS_MAIN(Rvuw4HostileTest)
#include "tst_tagundo_wholetags_rv4.moc"
