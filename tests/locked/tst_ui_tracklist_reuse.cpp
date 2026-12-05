// LOCKED ACCEPTANCE TEST (G3-1b: the very list given to the model again, under the same sort, is
// neither prepared nor sorted again). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE). The probe of the view switch at 17,000 rows: the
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
    void fourListsAreKept();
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

void TrackListReuseTest::fourListsAreKept()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    QList<QList<LibraryTrack>> lists;
    for (int i = 0; i < 5; ++i)
        lists.append(listOf(10, 1000 * (i + 1), QStringLiteral("l%1").arg(i)));
    for (int i = 1; i < 5; ++i)
        model.setTracks(lists.at(i)); // four lists: l1 to l4
    qint64 before = model.keysPrepared();
    model.setTracks(lists.at(1)); // kept
    QCOMPARE(model.keysPrepared(), before);
    model.setTracks(lists.at(0)); // a fifth: prepared, and the least recent (l2) goes
    QCOMPARE(model.keysPrepared(), before + 10);
    before = model.keysPrepared();
    model.setTracks(lists.at(4)); // still kept
    QCOMPARE(model.keysPrepared(), before);
    model.setTracks(lists.at(2)); // gone: prepared again
    QCOMPARE(model.keysPrepared(), before + 10);
}

QTEST_MAIN(TrackListReuseTest)
#include "tst_ui_tracklist_reuse.moc"
