// LOCKED ACCEPTANCE TEST (G3-1b: the very list given to the model again, under the same sort, is
// neither prepared nor sorted again). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, round 2). Relocked in G3-1b round 2: the row of
// four kept lists became "only lists somebody else holds, at most 16" (the review of G3-1b). The probe of the view switch at 17,000 rows: the
// model's sort was ~41 ms of a switch, on every switch. Counted by keysPrepared(), not timed.
#include <QtTest>

#include "tracklist/tracklistmodel.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QList<LibraryTrack> listOf(int count, qint64 firstId, const QString &stem)
{
    QList<LibraryTrack> out;
    for (int i = 0; i < count; ++i) {
        LibraryTrack t;
        t.id = firstId + i;
        // Titles in reverse of the ids, so a sort by Title is not the order given.
        t.path = QStringLiteral("/m/%1-%2.mp3").arg(stem).arg(i, 3, 10, QLatin1Char('0'));
        t.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("%1 %2").arg(stem).arg(count - i, 3, 10, QLatin1Char('0')) });
        t.tags.fields.insert(QStringLiteral("Artist"), { QStringLiteral("artist %1").arg(i % 3) });
        out.append(t);
    }
    return out;
}

QList<qint64> rowIds(const TrackListModel &model)
{
    QList<qint64> ids;
    for (int row = 0; row < model.rowCount(); ++row)
        ids.append(model.trackId(row));
    return ids;
}

}

class TrackListReuseTest : public QObject {
    Q_OBJECT
private slots:
    void theSameListAgainIsNotSortedAgain();
    void aListThatOnlyComparesEqualIsSortedAgain();
    void anotherSortSortsAgain();
    void aListNobodyElseHoldsGoes();
    void heldListsAreKeptUpToSixteen();
};

void TrackListReuseTest::theSameListAgainIsNotSortedAgain()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(30, 1, QStringLiteral("a"));
    const QList<LibraryTrack> b = listOf(20, 100, QStringLiteral("b"));
    const qint64 start = model.keysPrepared();
    model.setTracks(a);
    QCOMPARE(model.keysPrepared(), start + 30);
    const QList<qint64> first = rowIds(model);
    model.setTracks(b);
    QCOMPARE(model.keysPrepared(), start + 50);
    model.setTracks(a);
    QCOMPARE(model.keysPrepared(), start + 50);
    QCOMPARE(rowIds(model), first);
    QCOMPARE(first.first(), qint64(30)); // sorted by Title, not as given
}

void TrackListReuseTest::aListThatOnlyComparesEqualIsSortedAgain()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(30, 1, QStringLiteral("a"));
    model.setTracks(a);
    const qint64 before = model.keysPrepared();
    const QList<LibraryTrack> copy(a.cbegin(), a.cend()); // the same tracks, another list
    model.setTracks(copy);
    QCOMPARE(model.keysPrepared(), before + 30);
}

void TrackListReuseTest::anotherSortSortsAgain()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(30, 1, QStringLiteral("a"));
    model.setTracks(a);
    model.setSortFields({ QStringLiteral("-Title") });
    const qint64 before = model.keysPrepared();
    model.setTracks(a);
    QCOMPARE(model.keysPrepared(), before + 30);
    QCOMPARE(rowIds(model).first(), qint64(1));
}

void TrackListReuseTest::aListNobodyElseHoldsGoes()
{
    // T-REUSE round 2: the model keeps only lists somebody else holds. A list only the model holds
    // goes at the next setTracks, and at letGoUnheld().
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(10, 1, QStringLiteral("a"));
    const QList<LibraryTrack> c = listOf(10, 300, QStringLiteral("c"));
    model.setTracks(a);
    model.setTracks(listOf(10, 200, QStringLiteral("b"))); // nobody holds it after the call
    QCOMPARE(model.keptLists(), 2);
    model.setTracks(c);
    QCOMPARE(model.keptLists(), 2); // a and c; b went
    {
        const QList<LibraryTrack> d = listOf(10, 400, QStringLiteral("d"));
        model.setTracks(d);
        QCOMPARE(model.keptLists(), 3);
    }
    model.letGoUnheld(); // d's last holder is gone
    QCOMPARE(model.keptLists(), 2);
    const qint64 before = model.keysPrepared();
    model.setTracks(a);
    QCOMPARE(model.keysPrepared(), before);
}

void TrackListReuseTest::heldListsAreKeptUpToSixteen()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    QList<QList<LibraryTrack>> lists;
    for (int i = 0; i < 17; ++i)
        lists.append(listOf(5, 1000 * (i + 1), QStringLiteral("l%1").arg(i)));
    for (const QList<LibraryTrack> &one : std::as_const(lists))
        model.setTracks(one);
    QCOMPARE(model.keptLists(), 16);
    qint64 before = model.keysPrepared();
    model.setTracks(lists.at(16)); // the most recent
    QCOMPARE(model.keysPrepared(), before);
    model.setTracks(lists.at(0)); // the least recently used went
    QCOMPARE(model.keysPrepared(), before + 5);
}

QTEST_MAIN(TrackListReuseTest)
#include "tst_ui_tracklist_reuse.moc"
