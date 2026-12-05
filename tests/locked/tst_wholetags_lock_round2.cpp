// LOCKED ACCEPTANCE TEST (LOCK-WHOLE round 2: the count of unread APEv2 items is linear, locked by
// counting the work, not by time). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/tag-reading.md (R-HIDDEN, LOCK-WHOLE round 2). The review of LOCK-WHOLE
// (logs/review-fix-lock-whole-review.md: X3, a pairwise count, passed the gate at 44 s). Each tag is
// made here byte by byte.
#include <QtEndian>
#include <QtTest>

#include "tags/wholetags.h"

using namespace linuxbee;

namespace {

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// An APEv2 tag (header, items, footer) of text items with the keys given, each value "v".
QByteArray apeTagOfKeys(const QList<QByteArray> &keys)
{
    QByteArray body;
    for (const QByteArray &key : keys)
        body += le32(1) + le32(0) + key + '\0' + "v";
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(quint32(keys.size()))
            + le32(flags) + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

}

class WholeTagsLockRound2Test : public QObject {
    Q_OBJECT
private slots:
    void theUnreadCountLooksAtEachKeyOnce_data();
    void theUnreadCountLooksAtEachKeyOnce();
};

void WholeTagsLockRound2Test::theUnreadCountLooksAtEachKeyOnce_data()
{
    QTest::addColumn<int>("items");
    QTest::addColumn<int>("unread");
    QTest::newRow("3 items, one key twice") << 3 << 1;
    QTest::newRow("50,001 distinct keys: the last is not read") << 50001 << 1;
}

void WholeTagsLockRound2Test::theUnreadCountLooksAtEachKeyOnce()
{
    // R-HIDDEN, LOCK-WHOLE round 2: one key look for each item the tag library reads, no more.
    QFETCH(int, items);
    QFETCH(int, unread);
    QList<QByteArray> keys;
    if (items == 3) {
        keys = { "Artist", "Title", "ARTIST" };
    } else {
        for (int i = 0; i < items; ++i)
            keys.append(QByteArray("K") + QByteArray::number(i).rightJustified(5, '0'));
    }
    qint64 looks = -1;
    QCOMPARE(tags::apeItemsUnreadOf(apeTagOfKeys(keys), &looks), unread);
    QVERIFY2(looks == qint64(qMin(items, 50000)),
        qPrintable(QStringLiteral("%1 key looks for %2 items").arg(looks).arg(items)));
}

QTEST_MAIN(WholeTagsLockRound2Test)
#include "tst_wholetags_lock_round2.moc"
