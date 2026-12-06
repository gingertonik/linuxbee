// LOCKED ACCEPTANCE TEST (G3-2 round 4: the entries waiting to be freed are bounded while keys keep
// coming). Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/track-list.md (T-REUSE, "Search values", round 4). The review of round 3:
// any key within 250 ms held all freeing back, and the harness reached 263 waiting entries after two
// minutes of steady typing, tens of MB each at 17,000 tracks. Counted by searchListsWaitingToGo().
#include <QElapsedTimer>
#include <QtTest>

#include <memory>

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

void turns(int n)
{
    for (int i = 0; i < n; ++i)
        QCoreApplication::processEvents();
}

}

class TrackListReuseSearchRound4Test : public QObject {
    Q_OBJECT
private slots:
    void atMostFourWaitWhileKeysKeepComing();
    void aHoldEndsAfterTwoSecondsOfTyping();
};

void TrackListReuseSearchRound4Test::atMostFourWaitWhileKeysKeepComing()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    model.setTracks(b);
    int most = 0;
    for (int i = 0; i < 12; ++i) {
        model.setFilter(SearchQuery::parse(QStringLiteral("b%1").arg(i % 2))); // a key, every pass
        {
            const QList<LibraryTrack> a = listOf(50, 100 * (i + 1), QStringLiteral("a%1").arg(i));
            model.setTracks(a);
            model.setTracks(b);
        } // nobody but the model holds it now
        model.letGoUnheld();
        turns(3);
        most = std::max(most, model.searchListsWaitingToGo());
    }
    QVERIFY2(most <= 4, qPrintable(QString::number(most)));
    QVERIFY(model.searchListsWaitingToGo() > 0); // the window still holds the last ones back
    QTRY_COMPARE(model.searchListsWaitingToGo(), 0);
}

void TrackListReuseSearchRound4Test::aHoldEndsAfterTwoSecondsOfTyping()
{
    TrackListModel model;
    model.setSortFields({ QStringLiteral("Title") });
    const QList<LibraryTrack> b = listOf(5, 5000, QStringLiteral("b"));
    {
        const QList<LibraryTrack> a = listOf(50, 1, QStringLiteral("a"));
        model.setTracks(a);
        model.setTracks(b);
    }
    model.setFilter(SearchQuery::parse(QStringLiteral("b")));
    model.letGoUnheld();
    QCOMPARE(model.searchListsWaitingToGo(), 1);
    QElapsedTimer typing;
    typing.start();
    bool heldAtFirst = true;
    int key = 0;
    while (model.searchListsWaitingToGo() > 0 && typing.elapsed() < 6000) {
        model.setFilter(SearchQuery::parse(QStringLiteral("b%1").arg(key++ % 2))); // a key every 50 ms
        QTest::qWait(50);
        if (typing.elapsed() < 1000 && model.searchListsWaitingToGo() == 0)
            heldAtFirst = false;
    }
    QVERIFY(heldAtFirst); // the quiet window holds it back at first
    QCOMPARE(model.searchListsWaitingToGo(), 0); // and the hold ends while the keys keep coming
    QVERIFY2(typing.elapsed() < 6000, qPrintable(QString::number(typing.elapsed())));
}

QTEST_MAIN(TrackListReuseSearchRound4Test)
#include "tst_ui_tracklist_reuse_search_r4.moc"
