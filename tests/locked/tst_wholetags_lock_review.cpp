// LOCKED ACCEPTANCE TEST (the review of LOCK-WHOLE): an APEv2 item that R-HIDDEN counted as unread
// before LOCK-WHOLE (a binary item that is not a picture) stays counted when a later item has its
// key in upper case. LOCK-WHOLE adds kinds of unread items (tag-reading.md); it takes none away.
// Written by the reviewer, not the builder. Each file is made here byte by byte.
//
// Expected values: docs/spec/tag-reading.md (R-HIDDEN, round 3 and LOCK-WHOLE). `main` at 0bf9e75
// gives the same counts; fix-lock-whole at 2a9b50a gave 0 and 1.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <tuple>

#include "tags/tagreader.h"

using namespace linuxbee;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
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

QByteArray id3Of(const QByteArray &frames)
{
    const quint32 body = quint32(frames.size());
    QByteArray out = QByteArray("ID3") + char(4) + char(0) + char(0);
    for (int shift = 21; shift >= 0; shift -= 7)
        out += char((body >> shift) & 0x7f);
    return out + frames;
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

// An APEv2 tag (header, items, footer) of items given with their flags: 0 text, 2 binary.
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

}

class WholeTagsLockReviewTest : public QObject {
    Q_OBJECT
private slots:
    void aBinaryItemStaysUnreadWhenALaterKeyIsEqual_data();
    void aBinaryItemStaysUnreadWhenALaterKeyIsEqual();
};

void WholeTagsLockReviewTest::aBinaryItemStaysUnreadWhenALaterKeyIsEqual_data()
{
    QTest::addColumn<QByteArray>("ape");
    QTest::addColumn<int>("unread");
    QTest::newRow("binary Comment, then text COMMENT")
        << apeTagOf({ { 2u, "Comment", QByteArray("\0\1\2", 3) }, { 0u, "COMMENT", "c" } }) << 1;
    QTest::newRow("binary Data, then binary DATA") << apeTagOf(
        { { 2u, "Data", QByteArray("\0\1", 2) }, { 2u, "DATA", QByteArray("\3\4", 2) } })
                                                   << 2;
    QTest::newRow("text Comment, then binary COMMENT (as LOCK-WHOLE)")
        << apeTagOf({ { 0u, "Comment", "c" }, { 2u, "COMMENT", QByteArray("\0\1", 2) } }) << 2;
}

void WholeTagsLockReviewTest::aBinaryItemStaysUnreadWhenALaterKeyIsEqual()
{
    QFETCH(QByteArray, ape);
    QFETCH(int, unread);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("f.mp3"));
    {
        QFile f(path);
        const QByteArray bytes = id3Of(titleFrame("id3 title")) + mp3Audio() + ape;
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    }
    const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(path);
    QVERIFY(hidden.has_value());
    QCOMPARE(hidden->unread, unread);
}

QTEST_MAIN(WholeTagsLockReviewTest)
#include "tst_wholetags_lock_review.moc"
