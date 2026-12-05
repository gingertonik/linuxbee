// LOCKED ACCEPTANCE TEST (G3-2: a list given again brings back the search values made for it, so the
// first key after a switch back folds nothing). Written by the planner, not the builder. The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values"). The probe of the view switch
// at 17,000 rows (logs/probe-g3-1.out): a first key at once after a switch took 98.1 ms, and 3.6 ms
// once the search values were made. Counted by searchValuesFolded() and searchPrepared(), not timed.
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

class TrackListReuseSearchTest : public QObject {
    Q_OBJECT
private slots:
    void theListGivenAgainBringsItsSearchValues();
    void valuesHalfMadeComeBackAndTheRestAreMade();
    void aListChangedOnShowBringsNothingBack();
    void anotherWayOfFoldingIsMadeAgain();
};

void TrackListReuseSearchTest::theListGivenAgainBringsItsSearchValues()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(600, 1, QStringLiteral("a")); // more than one piece
    const QList<LibraryTrack> b = listOf(40, 5000, QStringLiteral("b"));
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(b);
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(a);
    QVERIFY(model.searchPrepared()); // at once: nothing is left to make
    const qint64 before = searchValuesFolded();
    model.setFilter(SearchQuery::parse(QStringLiteral("a01")));
    QCOMPARE(searchValuesFolded(), before); // the first key folds nothing
    QCOMPARE(model.rowCount(), 10); // a010 to a019
    QCOMPARE(rowIds(model).first(), qint64(11));
}

void TrackListReuseSearchTest::valuesHalfMadeComeBackAndTheRestAreMade()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(600, 1, QStringLiteral("a"));
    model.setTracks(a);
    QCoreApplication::processEvents(); // at most a piece or two is made
    model.setTracks(listOf(40, 5000, QStringLiteral("b")));
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    model.setFilter(SearchQuery::parse(QStringLiteral("art2")));
    QCOMPARE(model.rowCount(), 200);
    model.setFilter(SearchQuery::parse(QStringLiteral("a599")));
    QCOMPARE(rowIds(model), QList<qint64>{ 600 });
}

void TrackListReuseSearchTest::aListChangedOnShowBringsNothingBack()
{
    // What was made for a list that then changed on show (a track replaced) is not the list's own,
    // so none of it comes back with the list.
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> a = listOf(30, 1, QStringLiteral("a"));
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    LibraryTrack changed = a.at(10);
    changed.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("zzz") });
    model.upsertTracks({ changed });
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(listOf(5, 5000, QStringLiteral("b")));
    model.setTracks(a); // the list as it was given: track 11 is "a010"
    QTRY_VERIFY(model.searchPrepared());
    model.setFilter(SearchQuery::parse(QStringLiteral("zzz")));
    QCOMPARE(model.rowCount(), 0);
    model.setFilter(SearchQuery::parse(QStringLiteral("a010")));
    QCOMPARE(rowIds(model), QList<qint64>{ 11 });
}

void TrackListReuseSearchTest::anotherWayOfFoldingIsMadeAgain()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    QList<LibraryTrack> a = listOf(20, 1, QStringLiteral("a"));
    a[4].tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("Café") });
    const bool ignoring = model.searchIgnoresAccents();
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(listOf(5, 5000, QStringLiteral("b")));
    model.setSearchIgnoresAccents(!ignoring);
    QTRY_VERIFY(model.searchPrepared());
    model.setTracks(a);
    QTRY_VERIFY(model.searchPrepared());
    model.setFilter(SearchQuery::parse(QStringLiteral("cafe")));
    QCOMPARE(model.rowCount(), ignoring ? 0 : 1); // folded the way now in force
}

QTEST_MAIN(TrackListReuseSearchTest)
#include "tst_ui_tracklist_reuse_search.moc"
