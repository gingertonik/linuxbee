// LOCKED ACCEPTANCE TEST (G3-LOCK: the quiet window after a key runs from the end of the key's work,
// not only from its start). Written by the planner, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", the lock package). The review of
// G3-2 round 4: the first key after a switch to a section read again, during sustained typing, took
// 322 ms against main's 258: its own work outlasted the 250 ms window, so ordinary frees landed in it.
//
// Relocked in QUIET-CI (CI run 47646555473): a fixed 30,000 tracks took 2.5 s on the CI runner and
// 8.9 s under ASan, past round 4's 2 s hold bound, which then frees at once, as it should. The list is
// now sized to the machine: the key's work is timed on a small list first, and the real list is made
// to take about 400 ms, inside the band where the window can be told apart from both its start and the
// hold bound (60 to 1,500 ms). Outside that band the row is skipped, saying why.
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
        t.path = QStringLiteral("/m/%1-%2.mp3").arg(stem).arg(i, 6, 10, QLatin1Char('0'));
        t.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("%1 title %2").arg(stem).arg(i) });
        t.tags.fields.insert(QStringLiteral("Artist"), { QStringLiteral("Artist %1").arg(i % 97) });
        t.tags.fields.insert(QStringLiteral("Album"), { QStringLiteral("Album %1").arg(i % 311) });
        t.tags.fields.insert(QStringLiteral("Genre"), { QStringLiteral("Genre %1").arg(i % 13) });
        out.append(t);
    }
    return out;
}

// The key's work on `tracks`, nothing of them folded yet, in milliseconds (fractional).
double keyWorkMs(const QList<LibraryTrack> &tracks)
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    model.setTracks(tracks);
    QElapsedTimer t;
    t.start();
    model.setFilter(SearchQuery::parse(QStringLiteral("zz9")));
    return double(t.nsecsElapsed()) / 1e6;
}

}

class TrackListQuietEndTest : public QObject {
    Q_OBJECT
private slots:
    void theWindowRunsFromTheEndOfTheKeysWork();
};

void TrackListQuietEndTest::theWindowRunsFromTheEndOfTheKeysWork()
{
    // The size: about 400 ms of the key's work on this machine, in this build.
    const int probe = 2000;
    const double probeMs = std::max(0.5, keyWorkMs(listOf(probe, 900000, QStringLiteral("cal"))));
    const int size = std::clamp(int(probe * 400.0 / probeMs), probe, 120000);

    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> big = listOf(size, 100000, QStringLiteral("big"));
    {
        const QList<LibraryTrack> a = listOf(50, 1, QStringLiteral("a"));
        model.setTracks(a);
        model.setTracks(big); // nothing of big is folded yet: the key below folds it all
    }
    model.letGoUnheld();
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    QElapsedTimer call;
    call.start();
    model.setFilter(SearchQuery::parse(QStringLiteral("zz9"))); // a key whose own work is long
    const qint64 callMs = call.elapsed();
    QElapsedTimer after;
    after.start();
    while (model.searchListsWaitingToGo() > 0 && after.elapsed() < 5000)
        QTest::qWait(5);
    const qint64 freedMs = after.elapsed();
    QCOMPARE(model.searchListsWaitingToGo(), 0);
    QCOMPARE(model.rowCount(), 0);
    const QString seen = QStringLiteral("%1 tracks (sized from %2 ms for %3); the key's work took %4 ms; freed %5 ms after it ended")
                             .arg(size).arg(probeMs, 0, 'f', 1).arg(probe).arg(callMs).arg(freedMs);
    if (callMs < 60 || callMs > 1500)
        QSKIP(qPrintable(QStringLiteral("the key's work fell outside 60 to 1,500 ms, where the window can be told from its start and from the 2 s hold bound: ") + seen));
    // Freed no sooner than a whole window after the key's work ended (a 10 ms margin).
    QVERIFY2(freedMs >= 240, qPrintable(seen));
    qInfo().noquote() << seen;
}

QTEST_MAIN(TrackListQuietEndTest)
#include "tst_ui_tracklist_quiet_end.moc"
