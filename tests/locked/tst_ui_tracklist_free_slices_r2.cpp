// LOCKED ACCEPTANCE TEST (FREE-SLICES round 2: a key's turns free at most 2,000 tracks, and the waiting
// entries drain while keys keep coming). Written by the planner, not the builder. The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is reported,
// with the reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE "Search values", FREE-SLICES, round 4's bound). The
// review of round 1 (logs/review-fix-free-slices-review.md): with more than 4 entries waiting, the count
// bound freed a slice of 2,000 in each of a key's 4 turns (an ordinary key of 54.7 ms); and every slice
// ended the 2 s hold, so 4 entries (68,000 tracks) waited as long as typing lasted. The reviewer's
// variant B: slices of 500, and the hold ends only when an entry has gone. Counted by
// tracksWaitingToGo(), not timed: a "turn" is one pass of the event loop, and a key's turns are the 4
// after it, as in the steady probe.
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

// Puts `count` entries of `size` tracks each in the waiting list, with no turn run in between.
void letGoMany(TrackListModel &model, const QList<LibraryTrack> &b, int count, int size)
{
    for (int i = 0; i < count; ++i) {
        const QList<LibraryTrack> a = listOf(size, 100000 * (i + 1), QStringLiteral("a%1").arg(i));
        model.setTracks(a);
        model.setTracks(b);
    } // nobody but the model holds them now
    model.letGoUnheld();
}

}

class TrackListFreeSlicesRound2Test : public QObject {
    Q_OBJECT
private slots:
    void aKeysTurnsFreeAtMostTwoThousand();
    void theWaitingDrainWhileKeysKeepComing();
};

void TrackListFreeSlicesRound2Test::aKeysTurnsFreeAtMostTwoThousand()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 900000, QStringLiteral("b"));
    model.setTracks(b);
    letGoMany(model, b, 6, 3000);
    QCOMPARE(model.searchListsWaitingToGo(), 6); // more than 4: the count bound frees, window or not
    for (int key = 0; key < 3; ++key) {
        model.setFilter(SearchQuery::parse(QStringLiteral("b%1").arg(key % 2)));
        const qsizetype before = model.tracksWaitingToGo();
        qsizetype most = 0;
        for (int turn = 0; turn < 4; ++turn) {
            const qsizetype was = model.tracksWaitingToGo();
            QCoreApplication::processEvents();
            most = std::max(most, was - model.tracksWaitingToGo());
        }
        const qsizetype freed = before - model.tracksWaitingToGo();
        QVERIFY2(most <= 500, qPrintable(QStringLiteral("key %1: one turn freed %2").arg(key).arg(most)));
        QVERIFY2(freed <= 2000, qPrintable(QStringLiteral("key %1: its 4 turns freed %2").arg(key).arg(freed)));
        QVERIFY2(freed > 0, qPrintable(QStringLiteral("key %1: the count bound freed nothing").arg(key)));
    }
}

void TrackListFreeSlicesRound2Test::theWaitingDrainWhileKeysKeepComing()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 900000, QStringLiteral("b"));
    model.setTracks(b);
    model.setFilter(SearchQuery::parse(QStringLiteral("b")));
    letGoMany(model, b, 5, 4000);
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(20000));
    // A key every 50 ms, without a pause. The count bound takes the fifth entry at once; the 2 s hold
    // then takes one whole entry each time it runs out, so 4 more go in about 8 s.
    QElapsedTimer typing;
    typing.start();
    int key = 0;
    while (model.tracksWaitingToGo() > 0 && typing.elapsed() < 15000) {
        model.setFilter(SearchQuery::parse(QStringLiteral("b%1").arg(key++ % 2)));
        QTest::qWait(50);
    }
    const qint64 took = typing.elapsed();
    QCOMPARE(model.tracksWaitingToGo(), qsizetype(0));
    QCOMPARE(model.searchListsWaitingToGo(), 0);
    QVERIFY2(took < 12000, qPrintable(QStringLiteral("drained in %1 ms, %2 keys").arg(took).arg(key)));
}

QTEST_MAIN(TrackListFreeSlicesRound2Test)
#include "tst_ui_tracklist_free_slices_r2.moc"
