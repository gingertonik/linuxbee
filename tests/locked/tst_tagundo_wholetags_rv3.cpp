// LOCKED ACCEPTANCE TEST (UN-WHOLE-TAG round 4): the reviewer of round 3's proposed test
// (logs/review-uw3/proposed/tst_rvuw3_hostile.cpp), taken as it was written; only its file name
// is the planner's. The builder never edits it.
// Reviewer's proposed test (rvuw3), not locked. UN-WHOLE-TAG round 3: putInfoChunk on a WAV whose
// RIFF size counts bytes after its last chunk, where the tag library's save moves the INFO chunk's
// follower (an ID3 chunk it rewrites at the end, or an ID3 chunk added after an INFO chunk that was
// last): a write the step keeps is either refused before anything is written (the file byte for
// byte as it was), or its Undo does not fail and gives back what the reader showed and every INFO
// value. Never "the change is made, then the Undo fails": main undoes every row.
//
// Rows (each fixture made byte by byte from basic.wav, whose chunks are fmt, data, id3):
//   id3Trailing       fmt, LIST/INFO, the ID3 chunk (frames), data, 3 bytes the RIFF size counts
//   junkId3Trailing   fmt, LIST/INFO, a junk ID3 chunk, data, 3 bytes the RIFF size counts
//   infoLastTrailing  fmt, data, LIST/INFO, 3 bytes the RIFF size counts; no ID3 chunk
//   id3Plain          fmt, LIST/INFO, the ID3 chunk, data (the control: no trailing bytes)
//   noId3Trailing     fmt, LIST/INFO, data, 3 trailing bytes (y06, the control)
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

class Rvuw3HostileTest : public QObject {
    Q_OBJECT
private slots:
    void aWriteIsRefusedWholeOrUndoneWhole_data();
    void aWriteIsRefusedWholeOrUndoneWhole();

private:
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void Rvuw3HostileTest::aWriteIsRefusedWholeOrUndoneWhole_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("how");
    for (const char *kind : { "id3Trailing", "junkId3Trailing", "infoLastTrailing", "id3Plain", "noId3Trailing" }) {
        for (const char *how : { "title", "six", "remove", "rating" })
            QTest::newRow(QByteArray(kind).append(", ").append(how).constData())
                << QString::fromLatin1(kind) << QString::fromLatin1(how);
    }
}

void Rvuw3HostileTest::aWriteIsRefusedWholeOrUndoneWhole()
{
    QFETCH(QString, kind);
    QFETCH(QString, how);
    QVERIFY(m_dir.isValid());
    const QString data = QStringLiteral(LINUXBEE_TEST_DATA "/tags/");
    const QList<QByteArray> parts = chunksOf(bytesOf(data + QStringLiteral("basic.wav")));
    QCOMPARE(parts.size(), 3); // fmt, data, id3
    const QByteArray info = infoBody();
    const QByteArray list = QByteArray("LIST") + le32(quint32(info.size())) + info;
    const QByteArray junkBytes("not an id3 tag here!");
    const QByteArray junk = QByteArray("ID3 ") + le32(quint32(junkBytes.size())) + junkBytes;
    QByteArray body;
    if (kind == QLatin1String("id3Trailing") || kind == QLatin1String("id3Plain"))
        body = parts.at(0) + list + parts.at(2) + parts.at(1);
    else if (kind == QLatin1String("junkId3Trailing"))
        body = parts.at(0) + list + junk + parts.at(1);
    else if (kind == QLatin1String("infoLastTrailing"))
        body = parts.at(0) + parts.at(1) + list;
    else
        body = parts.at(0) + list + parts.at(1);
    if (kind != QLatin1String("id3Plain"))
        body += QByteArray(3, '\0');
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
    QVERIFY2(now.contains(parts.at(1)), "the data chunk is not as it was");
}

QTEST_GUILESS_MAIN(Rvuw3HostileTest)
#include "tst_tagundo_wholetags_rv3.moc"
