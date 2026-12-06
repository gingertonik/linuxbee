// LOCKED ACCEPTANCE TEST (AV-FILL: a narrowing builds no album; the tree reads as one filled afresh).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/album-view.md (AV-VIEW, "A narrowing"; AV-SHELL, AV-FILL). The probe of
// a key in the default panel at 17,000 rows (logs/probe-av.out): the album view rebuilt every album
// on each key that narrowed the list, about 44 ms of the 55. Counted by albumsBuilt(), not timed;
// the tree is compared, row for row, with a second view filled afresh with the same tracks.
#include <QTreeWidget>
#include <QtTest>

#include "albumview/albumtracksview.h"
#include "library/albumgroups.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

LibraryTrack made(qint64 id, const QString &artist, const QString &album, const QString &year,
    const QString &disc, const QString &number, const QString &title, int ms)
{
    LibraryTrack t;
    t.id = id;
    t.path = QStringLiteral("/music/%1.flac").arg(id, 3, 10, QLatin1Char('0'));
    const auto put = [&t](const char *field, const QString &value) {
        if (!value.isEmpty())
            t.tags.fields.insert(QString::fromLatin1(field), { value });
    };
    put("Album Artist", artist);
    put("Artist", artist);
    put("Album", album);
    put("Year", year);
    put("Disc#", disc);
    put("Track#", number);
    put("Title", title);
    t.tags.audio.durationMs = ms;
    t.tags.format = QStringLiteral("flac");
    return t;
}

// In the order of the view (AV-ORDER): three albums, the second on two discs.
QList<LibraryTrack> full()
{
    return {
        made(1, QStringLiteral("Air"), QStringLiteral("Moon Safari"), QStringLiteral("1998"), QString(), QStringLiteral("1"), QStringLiteral("La Femme d'Argent"), 431000),
        made(2, QStringLiteral("Air"), QStringLiteral("Moon Safari"), QStringLiteral("1998"), QString(), QStringLiteral("2"), QStringLiteral("Sexy Boy"), 298000),
        made(3, QStringLiteral("Air"), QStringLiteral("Moon Safari"), QStringLiteral("1998"), QString(), QStringLiteral("3"), QStringLiteral("All I Need"), 268000),
        made(4, QStringLiteral("Beatles"), QStringLiteral("White Album"), QStringLiteral("1968"), QStringLiteral("1"), QStringLiteral("1"), QStringLiteral("Back in the USSR"), 163000),
        made(5, QStringLiteral("Beatles"), QStringLiteral("White Album"), QStringLiteral("1968"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("Dear Prudence"), 236000),
        made(6, QStringLiteral("Beatles"), QStringLiteral("White Album"), QStringLiteral("1968"), QStringLiteral("2"), QStringLiteral("1"), QStringLiteral("Birthday"), 162000),
        made(7, QStringLiteral("Beatles"), QStringLiteral("White Album"), QStringLiteral("1968"), QStringLiteral("2"), QStringLiteral("2"), QStringLiteral("Yer Blues"), 241000),
        made(8, QStringLiteral("Can"), QStringLiteral("Tago Mago"), QStringLiteral("1971"), QString(), QStringLiteral("1"), QStringLiteral("Paperhouse"), 451000),
        made(9, QStringLiteral("Can"), QStringLiteral("Tago Mago"), QStringLiteral("1971"), QString(), QStringLiteral("2"), QStringLiteral("Mushroom"), 243000),
    };
}

QList<LibraryTrack> only(const QList<LibraryTrack> &from, const QList<qint64> &ids)
{
    QList<LibraryTrack> out;
    for (const LibraryTrack &t : from)
        if (ids.contains(t.id))
            out.append(t);
    return out;
}

// The tree as text: every row, its columns, whether it can be selected, spans the columns, is
// expanded, and how many rows it holds.
QStringList dump(const AlbumTracksView &view)
{
    const QTreeWidget *tree = view.findChild<QTreeWidget *>(QStringLiteral("albumTree"));
    QStringList out;
    if (!tree)
        return { QStringLiteral("no albumTree") };
    for (int g = 0; g < tree->topLevelItemCount(); ++g) {
        const QTreeWidgetItem *heading = tree->topLevelItem(g);
        out.append(QStringLiteral("H|%1|kids=%2|open=%3|span=%4|hidden=%5")
                       .arg(heading->text(0)).arg(heading->childCount()).arg(heading->isExpanded())
                       .arg(heading->isFirstColumnSpanned()).arg(heading->isHidden()));
        for (int c = 0; c < heading->childCount(); ++c) {
            const QTreeWidgetItem *row = heading->child(c);
            out.append(QStringLiteral("  R|%1|%2|%3|sel=%4|span=%5|hidden=%6|tip=%7")
                           .arg(row->text(0), row->text(1), row->text(2))
                           .arg(bool(row->flags() & Qt::ItemIsSelectable)).arg(row->isFirstColumnSpanned())
                           .arg(row->isHidden()).arg(row->toolTip(1)));
        }
    }
    return out;
}

// A second view, filled once, afresh, with `tracks`.
QStringList fresh(const QList<LibraryTrack> &tracks, QList<AlbumGroup> *groups = nullptr)
{
    AlbumTracksView other;
    other.resize(600, 400);
    other.setTracks(tracks);
    if (groups)
        *groups = other.groups();
    return dump(other);
}

}

class AlbumViewNarrowTest : public QObject {
    Q_OBJECT
private slots:
    void aNarrowingBuildsNoAlbumAndReadsAsFresh();
    void widenedAgainBuildsNoAlbum();
    void discRowsFollowWhatIsShown();
    void aNarrowingThatJoinsTwoAlbumsReadsAsFresh();
    void aChangedTrackIsBuiltAgain();
    void theSelectionStaysOnTheTracksStillShown();
};

void AlbumViewNarrowTest::aNarrowingBuildsNoAlbumAndReadsAsFresh()
{
    AlbumTracksView view;
    view.resize(600, 400);
    const QList<LibraryTrack> all = full();
    view.setTracks(all);
    const int built = view.albumsBuilt();
    QCOMPARE(built, 3);
    const QList<LibraryTrack> some = only(all, { 2, 3, 5, 9 }); // every album keeps a track
    view.setTracks(some);
    QCOMPARE(view.albumsBuilt(), built);
    QList<AlbumGroup> groups;
    QCOMPARE(dump(view), fresh(some, &groups));
    QCOMPARE(view.groups(), groups); // the heading text follows: 2 tracks, 1 track, 1 track
    const QList<LibraryTrack> fewer = only(all, { 3, 9 }); // the second album goes
    view.setTracks(fewer);
    QCOMPARE(view.albumsBuilt(), built);
    QCOMPARE(dump(view), fresh(fewer, &groups));
    QCOMPARE(view.groups(), groups);
    view.setTracks({ }); // nothing shown
    QCOMPARE(view.albumsBuilt(), built);
    QCOMPARE(dump(view), fresh({ }));
}

void AlbumViewNarrowTest::widenedAgainBuildsNoAlbum()
{
    AlbumTracksView view;
    view.resize(600, 400);
    const QList<LibraryTrack> all = full();
    view.setTracks(all);
    const int built = view.albumsBuilt();
    view.setTracks(only(all, { 1 }));
    view.setTracks(all); // the search box emptied
    QCOMPARE(view.albumsBuilt(), built);
    QCOMPARE(dump(view), fresh(all));
    view.setTracks(only(all, { 4, 6, 8 }));
    view.setTracks(only(all, { 1, 4, 5, 6, 8 }));
    QCOMPARE(view.albumsBuilt(), built);
    QCOMPARE(dump(view), fresh(only(all, { 1, 4, 5, 6, 8 })));
}

void AlbumViewNarrowTest::discRowsFollowWhatIsShown()
{
    AlbumTracksView view;
    view.resize(600, 400);
    const QList<LibraryTrack> all = full();
    view.setTracks(all);
    const QList<LibraryTrack> discTwo = only(all, { 6, 7 }); // no disc row: the album's first disc
    view.setTracks(discTwo);
    QCOMPARE(dump(view), fresh(discTwo));
    const QList<LibraryTrack> both = only(all, { 5, 7 }); // a disc row before Yer Blues
    view.setTracks(both);
    QCOMPARE(dump(view), fresh(both));
}

void AlbumViewNarrowTest::aNarrowingThatJoinsTwoAlbumsReadsAsFresh()
{
    // AV-GROUPS: the same album met again later is a second group. Take away what stands between,
    // and the two runs are one group in a fresh fill.
    QList<LibraryTrack> all = full();
    all.insert(3, made(20, QStringLiteral("Air"), QStringLiteral("Premiers Symptomes"), QStringLiteral("1997"), QString(), QStringLiteral("1"), QStringLiteral("Modular Mix"), 300000));
    all.insert(4, made(21, QStringLiteral("Air"), QStringLiteral("Moon Safari"), QStringLiteral("1998"), QString(), QStringLiteral("9"), QStringLiteral("Le Voyage"), 200000));
    AlbumTracksView view;
    view.resize(600, 400);
    view.setTracks(all);
    QCOMPARE(view.groups().size(), 5);
    const QList<LibraryTrack> joined = only(all, { 1, 2, 21, 8 });
    view.setTracks(joined);
    QList<AlbumGroup> groups;
    QCOMPARE(dump(view), fresh(joined, &groups));
    QCOMPARE(view.groups(), groups);
    QCOMPARE(groups.size(), 2);
}

void AlbumViewNarrowTest::aChangedTrackIsBuiltAgain()
{
    AlbumTracksView view;
    view.resize(600, 400);
    QList<LibraryTrack> all = full();
    view.setTracks(all);
    QList<LibraryTrack> some = only(all, { 1, 2, 8 });
    some[1].tags.fields.insert(QStringLiteral("Title"), { QStringLiteral("Sexy Boy (edit)") });
    view.setTracks(some);
    QCOMPARE(dump(view), fresh(some));
}

void AlbumViewNarrowTest::theSelectionStaysOnTheTracksStillShown()
{
    AlbumTracksView view;
    view.resize(600, 400);
    const QList<LibraryTrack> all = full();
    view.setTracks(all);
    view.selectTracks({ 2, 5, 8 });
    QCOMPARE(view.selectedTrackIds(), (QList<qint64>{ 2, 5, 8 }));
    view.setTracks(only(all, { 2, 3, 8, 9 }));
    QCOMPARE(view.selectedTrackIds(), (QList<qint64>{ 2, 8 }));
    view.setTracks(all);
    QCOMPARE(view.selectedTrackIds(), (QList<qint64>{ 2, 8 }));
}

QTEST_MAIN(AlbumViewNarrowTest)
#include "tst_ui_albumview_narrow.moc"
