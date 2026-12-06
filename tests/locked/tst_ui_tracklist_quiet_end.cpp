// LOCKED ACCEPTANCE TEST (G3-LOCK: the quiet window after a key runs from the end of the key's work,
// not only from its start). Written by the planner, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", the lock package). The review of
// G3-2 round 4: the first key after a switch to a section read again, during sustained typing, took
// 322 ms against main's 258: its own work outlasted the 250 ms window, so ordinary frees landed in it.
#include <QElapsedTimer>
#include <QtTest>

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
        t.tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("%1 title %2").arg(stem).arg(i) });
        t.tags.fields.insert(QStringLiteral("Artist"), { QStringLiteral("Artist %1").arg(i % 97) });
        t.tags.fields.insert(QStringLiteral("Album"), { QStringLiteral("Album %1").arg(i % 311) });
        t.tags.fields.insert(QStringLiteral("Genre"), { QStringLiteral("Genre %1").arg(i % 13) });
        out.append(t);
    }
    return out;
}

}

class TrackListQuietEndTest : public QObject {
    Q_OBJECT
private slots:
    void theWindowRunsFromTheEndOfTheKeysWork();
};

void TrackListQuietEndTest::theWindowRunsFromTheEndOfTheKeysWork()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> big = listOf(30000, 100000, QStringLiteral("big"));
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
    QVERIFY2(callMs >= 60, qPrintable(QStringLiteral("the key's work took %1 ms; too quick to tell the start of the window from its end").arg(callMs)));
    QElapsedTimer after;
    after.start();
    while (model.searchListsWaitingToGo() > 0 && after.elapsed() < 5000)
        QTest::qWait(5);
    QCOMPARE(model.searchListsWaitingToGo(), 0);
    // Freed no sooner than a whole window after the key's work ended (a 10 ms margin).
    QVERIFY2(after.elapsed() >= 240,
        qPrintable(QStringLiteral("freed %1 ms after the key's work ended (the work took %2 ms)").arg(after.elapsed()).arg(callMs)));
    QCOMPARE(model.rowCount(), 0);
}

QTEST_MAIN(TrackListQuietEndTest)
#include "tst_ui_tracklist_quiet_end.moc"
