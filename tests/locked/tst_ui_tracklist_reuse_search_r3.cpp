// LOCKED ACCEPTANCE TEST (G3-2 round 3: a list let go goes aside whole, its tracks, keys, order and
// values, to be freed later; nothing is freed within the quiet window after a key). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", round 3). The review of round 2:
// the window's own write with 5 sections kept took 112 ms against main's 103, because the kept
// track lists were still freed inside the call; moving whole entries aside made it 12.9 ms, with
// turns of about 23 ms after it. Counted by keptLists() and searchListsWaitingToGo(), not timed.
#include <QtTest>

#include "search/search.h"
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
        t.path = QStringLiteral("/m/%1-%2.mp3").arg(stem).arg(i, 3, 10, QLatin1Char('0'));
        t.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("%1%2").arg(stem).arg(i, 3, 10, QLatin1Char('0')) });
        out.append(t);
    }
    return out;
}

}

class TrackListReuseSearchRound3Test : public QObject {
    Q_OBJECT
private slots:
    void anEntryWithoutValuesGoesAsideToo();
    void aKeyHoldsTheFreeingBack();
    void anEntryLetGoJustAfterAKeyWaits();
    void aListBackAfterTheWayChangedIsMadeAgainAhead();
};

void TrackListReuseSearchRound3Test::anEntryWithoutValuesGoesAsideToo()
{
    // A list changed on show keeps no values (round 1); let go, its entry still goes aside whole,
    // with its tracks, keys and order, and is freed later.
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(40, 1, QStringLiteral("a"));
        model.setTracks(a);
        LibraryTrack changed = a.at(3);
        changed.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("zzz") });
        model.upsertTracks({ changed }); // no longer the list given: no values are kept for it
        model.setTracks(b);
        QCOMPARE(model.keptLists(), 2);
    } // nobody but the model holds a now
    model.letGoUnheld();
    QCOMPARE(model.keptLists(), 1);
    QCOMPARE(model.searchListsWaitingToGo(), 1); // the whole entry, values or none
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0);
}

void TrackListReuseSearchRound3Test::aKeyHoldsTheFreeingBack()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(300, 1, QStringLiteral("a"));
        model.setTracks(a);
        QTRY_VERIFY(model.searchPrepared());
        model.setTracks(b);
    }
    model.letGoUnheld();
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    model.setFilter(SearchQuery::parse(QStringLiteral("b0"))); // a key
    for (int i = 0; i < 3; ++i)
        QCoreApplication::processEvents();
    QCOMPARE(model.searchListsWaitingToGo(), 1); // not freed on the turns that follow a key
    QCOMPARE(model.rowCount(), 5);
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0); // freed once the typing pauses
    QCOMPARE(model.rowCount(), 5);
}

void TrackListReuseSearchRound3Test::anEntryLetGoJustAfterAKeyWaits()
{
    // A key while nothing waits, then a list let go within the quiet window (a library change
    // while typing): it is not freed on the turns that follow, only once the typing pauses.
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(300, 1, QStringLiteral("a"));
        model.setTracks(a);
        QTRY_VERIFY(model.searchPrepared());
        model.setTracks(b);
    }
    QCOMPARE(model.searchListsWaitingToGo(), 0);
    model.setFilter(SearchQuery::parse(QStringLiteral("b0"))); // a key, nothing waiting
    model.letGoUnheld(); // at once after it
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    for (int i = 0; i < 3; ++i)
        QCoreApplication::processEvents();
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0);
    QCOMPARE(model.rowCount(), 5);
}

void TrackListReuseSearchRound3Test::aListBackAfterTheWayChangedIsMadeAgainAhead()
{
    // Values made the other way of folding are made again ahead, in the pieces, so the first key
    // after the list comes back folds nothing.
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(40, 1, QStringLiteral("a"));
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(b);
    model.setSearchIgnoresAccents(!model.searchIgnoresAccents());
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    const qint64 before = searchValuesFolded();
    model.setFilter(SearchQuery::parse(QStringLiteral("a01")));
    QCOMPARE(searchValuesFolded(), before);
    QCOMPARE(model.rowCount(), 10);
}

QTEST_MAIN(TrackListReuseSearchRound3Test)
#include "tst_ui_tracklist_reuse_search_r3.moc"
