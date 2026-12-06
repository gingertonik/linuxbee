// LOCKED ACCEPTANCE TEST (FREE-SLICES: an entry waiting to be freed goes a slice at a time, at most
// 2,000 tracks a turn, never a whole list in one turn). Written by the planner, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be wrong
// is reported, with the reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", FREE-SLICES). The G3-LOCK
// diagnostic (logs/probe-g3l-diag-*.log): a whole entry of 17,000 tracks took 28 to 39 ms to free in
// one turn; under steady typing round 4's bound put that turn on ordinary keys, three of which went
// over 50 ms (77.2, 71.5, 63.6). Counted by tracksWaitingToGo(), not timed.
#include <QElapsedTimer>
#include <QtTest>

#include <algorithm>

#include "search/search.h"
#include "tracklist/tracklistmodel.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QList<LibraryTrack> listOf(int count, qint64 firstId, const QString &stem)
{
    QList<LibraryTrack> out;
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        LibraryTrack t;
        t.id = firstId + i;
        t.path = QStringLiteral("/m/%1-%2.mp3").arg(stem).arg(i, 5, 10, QLatin1Char('0'));
        t.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("%1 %2").arg(stem).arg(i) });
        out.append(t);
    }
    return out;
}

}

class TrackListFreeSlicesTest : public QObject {
    Q_OBJECT
private slots:
    void aLargeEntryGoesASliceATurn();
    void aSmallEntryGoesInOneTurn();
};

void TrackListFreeSlicesTest::aLargeEntryGoesASliceATurn()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 900000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(9000, 1, QStringLiteral("a"));
        model.setTracks(a);
        QTRY_VERIFY_WITH_TIMEOUT(model.searchPrepared(), 30000); // its keys and its search values too
        model.setTracks(b);
    } // nobody but the model holds a now
    model.letGoUnheld();
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(9000));
    // No key is typed, so nothing holds the freeing back: it goes turn by turn.
    int turnsThatFreed = 0;
    qsizetype most = 0;
    QElapsedTimer limit;
    limit.start();
    while (model.searchListsWaitingToGo() > 0 && limit.elapsed() < 10000) {
        const qsizetype before = model.tracksWaitingToGo();
        QCoreApplication::processEvents();
        const qsizetype freed = before - model.tracksWaitingToGo();
        if (freed > 0)
            ++turnsThatFreed;
        most = std::max(most, freed);
    }
    QCOMPARE(model.searchListsWaitingToGo(), 0);
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(0));
    QVERIFY2(most <= 2000, qPrintable(QStringLiteral("one turn freed %1 tracks").arg(most)));
    QVERIFY2(turnsThatFreed >= 5, qPrintable(QStringLiteral("freed in %1 turns").arg(turnsThatFreed)));
    QCOMPARE(model.rowCount(), 5);
}

void TrackListFreeSlicesTest::aSmallEntryGoesInOneTurn()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 900000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(300, 1, QStringLiteral("a"));
        model.setTracks(a);
        model.setTracks(b);
    }
    model.letGoUnheld();
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(300));
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0);
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(0));
}

QTEST_MAIN(TrackListFreeSlicesTest)
#include "tst_ui_tracklist_free_slices.moc"
