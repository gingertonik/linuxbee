// LOCKED ACCEPTANCE TEST (G3-2 round 2: a list of the same size that is not the list kept takes none
// of its search values; the kept entries of lists let go, their tracks, keys, order and values, are
// freed later, not inside the call that lets them go. Reworded in round 3; no check changed).
// Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", round 2). The review of G3-2:
// a fault matching kept values by size (M5) passed the four rows of tst_ui_tracklist_reuse_search
// and gave 1,239 wrong searches in the window; freeing the kept values inside the window's own write
// cost +15 to +37 ms there.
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
        t.tags.fields.insert(QStringLiteral("Artist"), { QStringLiteral("art%1").arg(i % 3) });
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

class TrackListReuseSearchRound2Test : public QObject {
    Q_OBJECT
private slots:
    void aListOfTheSameSizeTakesNoneOfTheValuesKept();
    void theValuesOfListsLetGoAreFreedLater();
};

void TrackListReuseSearchRound2Test::aListOfTheSameSizeTakesNoneOfTheValuesKept()
{
    // The window's case: a list read again after an edit is a new list of the same size.
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(30, 1, QStringLiteral("a"));
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    QList<LibraryTrack> again(a.cbegin(), a.cend()); // another list, the same size
    again[10].tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("zzz") });
    model.setTracks(b);
    model.setTracks(again);
    QTRY_VERIFY(model.searchPrepared());
    model.setFilter(SearchQuery::parse(QStringLiteral("zzz")));
    QCOMPARE(rowIds(model), QList<qint64>{ 11 });
    model.setFilter(SearchQuery::parse(QStringLiteral("a010")));
    QCOMPARE(model.rowCount(), 0);
    QVERIFY(a.at(10).tags.fields.value(QStringLiteral("Title")) == QStringList{ QStringLiteral("a010") });
}

void TrackListReuseSearchRound2Test::theValuesOfListsLetGoAreFreedLater()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(600, 1, QStringLiteral("a"));
        model.setTracks(a);
        QTRY_VERIFY(model.searchPrepared());
        model.setTracks(b); // a's values go with its kept entry
        QCOMPARE(model.keptLists(), 2);
        QCOMPARE(model.searchListsWaitingToGo(), 0);
    } // nobody but the model holds a now
    model.letGoUnheld();
    QCOMPARE(model.keptLists(), 1);
    QCOMPARE(model.searchListsWaitingToGo(), 1); // the whole entry, not freed inside the call
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0); // freed on a later turn of the event loop
    model.setTracks(b);
    QTRY_VERIFY(model.searchPrepared());
}

QTEST_MAIN(TrackListReuseSearchRound2Test)
#include "tst_ui_tracklist_reuse_search_r2.moc"
