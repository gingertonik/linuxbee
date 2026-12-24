// LOCKED ACCEPTANCE TEST (N-8a: a server's playlists changed through the one queue). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS) and design 14, section 5.3, as ruled on 12-20 (the core only; a
// version not sent kept beside the catalogue, never as a playlist file). The rig is tst_remote_ratings', with an
// owned list pl1 ("Mix": s1, s2, s3) and a read-only pl2 on the fake.
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <algorithm>
#include <functional>
#include <optional>

#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/plays.h"
#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QList<quint64> tokens;
    void load(const QString &) override { }
    void play() override { }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &, double, quint64 token) override { tokens.append(token); }
    bool playsRemote() const override { return true; }
    // The file is heard to its end: its length, then its position in steps to the end.
    void hearWhole(qint64 ms = 60000)
    {
        emit durationChanged(ms);
        for (qint64 at = 0; at <= ms; at += 5000)
            emit positionChanged(at);
    }
    void end() { emit ended(); }
    void join() { emit advanced(tokens.isEmpty() ? 0 : tokens.last()); }
};

quint16 aClosedPort()
{
    QTcpServer closed;
    if (!closed.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = closed.serverPort();
    closed.close();
    return port;
}

struct Rig {
    QTemporaryDir dir;
    FakeSubsonic fake;
    qint64 nowMs = 1797700000000; // the test's clock
    PlayQueue queue;
    Tape tape;
    Player player { &queue, &tape };
    std::unique_ptr<Plays> plays;
    std::function<void(FakeSubsonic &)> before; // what the server holds at the first sync
    qsizetype mark = 0; // (N-8a) the requests before a row's own

    QString remoteData() const { return dir.path() + s(u"/remote"); }
    QString db() const { return remoteData() + s(u"/n1/remote.db"); }
    Server server() const { return { s(u"n1"), fake.url(), fake.key }; }
    Server unreached() const
    {
        return { s(u"n1"), QUrl(s(u"http://127.0.0.1:%1").arg(aClosedPort())), fake.key };
    }
    QString uri(const QString &id) const { return songUri(s(u"n1"), id); }

    bool sync()
    {
        QDir().mkpath(remoteData() + s(u"/n1"));
        Catalogue catalogue;
        if (!catalogue.open(db(), s(u"n1"), nullptr))
            return false;
        Sync run(server(), &catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &r) { report = r; });
        run.start();
        QElapsedTimer t;
        t.start();
        while (!report && t.elapsed() < 30000)
            QTest::qWait(10);
        return report && report->completed;
    }
    bool start(int songs = 5)
    {
        if (!fake.listen())
            return false;
        fake.fill(songs);
        // (N-8a) an owned list, and a read-only one
        FakeSubsonic::Playlist mix;
        mix.id = QStringLiteral("pl1");
        mix.name = QStringLiteral("Mix");
        mix.songIds = { QStringLiteral("s1"), QStringLiteral("s2"), QStringLiteral("s3") };
        fake.playlists.append(mix);
        FakeSubsonic::Playlist smart;
        smart.id = QStringLiteral("pl2");
        smart.name = QStringLiteral("Smart");
        smart.readonly = true;
        smart.songIds = { QStringLiteral("s4") };
        fake.playlists.append(smart);
        if (before)
            before(fake);
        if (!sync())
            return false;
        make();
        mark = fake.requests.size(); // (N-8a) what the rig's own sync asked (getPlaylist among it) is not a row's
        return true;
    }
    void make()
    {
        plays = std::make_unique<Plays>(remoteData(), [this] { return QDateTime::fromMSecsSinceEpoch(nowMs, QTimeZone::UTC); });
        plays->setTimeoutMs(2000);
        plays->setRetryMs(200);
        plays->watch(&player);
        plays->catalogueSynced(QStringLiteral("n1")); // (N-6 round 2) the rig synced before it made this
    }
    // The scrobbles the fake was sent: (id, time) of the submissions, or of the now-playings.
    QList<std::pair<QString, qint64>> scrobbles(bool submissions = true) const
    {
        QList<std::pair<QString, qint64>> out;
        for (const FakeSubsonic::Request &r : fake.requestsTo(s(u"scrobble"))) {
            const bool submission = r.query.queryItemValue(s(u"submission")) != QLatin1String("false");
            if (submission == submissions)
                out.append({ r.query.queryItemValue(s(u"id")), r.query.queryItemValue(s(u"time")).toLongLong() });
        }
        return out;
    }
};

using Sent = QList<std::pair<QString, qint64>>;

// What the fake was sent, in order (now-playings left out): "scrobble s1", "setRating s2 4", "getPlaylist pl1",
// "createPlaylist pl1 Mix s1,s2", "createPlaylist - Copy s1,s3", "deletePlaylist pl1".
QStringList sentLog(const Rig &r)
{
    QStringList out;
    for (qsizetype i = r.mark; i < r.fake.requests.size(); ++i) {
        const FakeSubsonic::Request &x = r.fake.requests.at(i);
        const QString id = x.query.queryItemValue(s(u"id"));
        if (x.endpoint == QLatin1String("scrobble") && x.query.queryItemValue(s(u"submission")) != QLatin1String("false"))
            out.append(s(u"scrobble ") + id);
        else if (x.endpoint == QLatin1String("setRating"))
            out.append(s(u"setRating ") + id + u' ' + x.query.queryItemValue(s(u"rating")));
        else if (x.endpoint == QLatin1String("getPlaylist") || x.endpoint == QLatin1String("deletePlaylist"))
            out.append(x.endpoint + u' ' + id);
        else if (x.endpoint == QLatin1String("createPlaylist")) {
            const QString list = x.query.queryItemValue(s(u"playlistId"));
            out.append(s(u"createPlaylist ") + (list.isEmpty() ? s(u"-") : list) + u' '
                + x.query.queryItemValue(s(u"name")) + u' ' + x.query.allQueryItemValues(s(u"songId")).join(u','));
        }
    }
    return out;
}

QStringList listOf(Rig &r, const QString &id)
{
    Catalogue c;
    if (!c.open(r.db(), s(u"n1"), nullptr))
        return { s(u"(no catalogue)") };
    return c.playlistSongs(id);
}

QString nameOf(Rig &r, const QString &id)
{
    Catalogue c;
    if (!c.open(r.db(), s(u"n1"), nullptr))
        return s(u"(no catalogue)");
    for (const auto &[listId, name] : c.playlists())
        if (listId == id)
            return name;
    return s(u"(no list)");
}

const FakeSubsonic::Playlist *onServer(const Rig &r, const QString &id)
{
    for (const FakeSubsonic::Playlist &p : r.fake.playlists)
        if (p.id == id)
            return &p;
    return nullptr;
}

void countPlay(Rig &r, const QString &id)
{
    r.queue.playNow({ r.uri(id) }, 0);
    QTRY_COMPARE(r.player.currentPath(), r.uri(id));
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
}

LibraryTrack local(const QString &album, const QString &disc, const QString &track)
{
    LibraryTrack t;
    t.path = QStringLiteral("/music/") + album + u'-' + disc + u'-' + track + QStringLiteral(".flac");
    t.tags.fields.insert(QStringLiteral("Album"), { album });
    if (!disc.isEmpty())
        t.tags.fields.insert(QStringLiteral("Disc#"), { disc });
    t.tags.fields.insert(QStringLiteral("Track#"), { track });
    return t;
}

// No playlist file anywhere under the test's folder (RM-GUARD).
QString aPlaylistFile(Rig &r)
{
    QDirIterator it(r.dir.path(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString f = it.next().toLower();
        if (f.endsWith(QLatin1String(".m3u")) || f.endsWith(QLatin1String(".m3u8")) || f.endsWith(QLatin1String(".pls")))
            return f;
    }
    return {};
}

}

namespace {

// (N-6 round 4) Another writer holds remote.db for as long as this lives.
struct Hold {
    QString name = QStringLiteral("rv-review-hold");
    bool ok = false;
    explicit Hold(const QString &path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(QStringLiteral("BEGIN IMMEDIATE"));
    }
    void release()
    {
        if (name.isEmpty())
            return;
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            if (db.isOpen()) {
                QSqlQuery(db).exec(QStringLiteral("ROLLBACK"));
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(name);
        name.clear();
    }
    ~Hold() { release(); }
};

}

class RemoteListsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void anEditIsSentAsOneWholeList();
    void aListChangedOnTheServerMeanwhileIsKeptNotSent();
    void whatCannotBeChangedIsRefused();
    void aDeleteIsSentAfterTheCheck();
    void aDeleteOfAChangedListIsNotSent();
    void twoEditsMadeOfflineSendTheLast();
    void copyToNavidromeMatchesByAlbumDiscAndTrack();
    void editsAndPlaysGoInOneOrder();
    void aWaitingEditIsShownOverASync();
    void aSentEditIsNotSentAgain();
    void aVersionNotSentIsNeverLost();
    void aSecondEditFollowsTheFirstThoughTheFileIsHeld();
    void aLongListIsEditedToo();
};

void RemoteListsTest::anEditIsSentAsOneWholeList()
{
    // RM-LISTS: an edit is the whole new list and its name, shown at once; after getPlaylist shows the list unchanged,
    // one createPlaylist with playlistId, every song in order, duplicates kept.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QString error;
    QVERIFY2(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix 2"), { s(u"s3"), s(u"s1"), s(u"s1") }, &error),
        qPrintable(error));
    QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s3"), s(u"s1"), s(u"s1") }));
    QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix 2"));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty()); // the end: a list waited for in the middle is there for a moment
    QCOMPARE(sentLog(r), // round 2: the new name goes in an updatePlaylist, and getPlaylist then gives the `changed`
        (QStringList { s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix 2 s3,s1,s1"), s(u"getPlaylist pl1") }));
    QCOMPARE(onServer(r, s(u"pl1"))->name, s(u"Mix 2"));
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s3"), s(u"s1"), s(u"s1") }));
    for (const FakeSubsonic::Request &x : r.fake.requestsTo(s(u"createPlaylist"))) {
        QCOMPARE(x.method, QByteArray("POST"));
        QVERIFY(!x.urlQuery.hasQueryItem(s(u"apiKey")));
    }
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemoteListsTest::aListChangedOnTheServerMeanwhileIsKeptNotSent()
{
    // RM-LISTS: the list changed on the server after the edit began. The server's list stays; the edit is kept beside
    // the catalogue, named and said, and no playlist file is written.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(sentLog(r), QStringList { s(u"getPlaylist pl1") });
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s4") });
    const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n1"));
    QCOMPARE(kept.size(), 1);
    QCOMPARE(kept.first().playlistId, s(u"pl1"));
    QCOMPARE(kept.first().name, Plays::keptListName(s(u"Mix")));
    QCOMPARE(kept.first().songIds, QStringList { s(u"s2") });
    QVERIFY(Plays::keptListName(s(u"Mix")).startsWith(s(u"Mix (edited on ")));
    QVERIFY(Plays::keptListName(s(u"Mix")).endsWith(s(u", not sent)")));
    QCOMPARE(said.first().at(0).toString(), s(u"n1"));
    QCOMPARE(said.first().at(1).toString(),
        s(u"\"Mix\" changed on Navidrome meanwhile: your version is kept as \"") + Plays::keptListName(s(u"Mix"))
            + s(u"\"."));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(aPlaylistFile(r), QString());
}

void RemoteListsTest::whatCannotBeChangedIsRefused()
{
    // RM-LISTS: a read-only list, a list the catalogue does not hold, a song it does not hold: refused with the words,
    // nothing changed, queued or sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QString error;
    QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl2"), s(u"Smart"), { s(u"s1") }, &error));
    QCOMPARE(error, s(u"This playlist is read-only on Navidrome."));
    QVERIFY(!r.plays->deletePlaylist(s(u"n1"), s(u"pl2"), &error));
    QCOMPARE(error, s(u"This playlist is read-only on Navidrome."));
    QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl9"), s(u"None"), { s(u"s1") }, &error));
    QCOMPARE(error, s(u"The playlist is not in Navidrome's catalogue."));
    QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s99") }, &error));
    QCOMPARE(error, s(u"A song is not in Navidrome's catalogue."));
    QTest::qWait(300);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(sentLog(r).isEmpty());
    QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
    QCOMPARE(listOf(r, s(u"pl2")), QStringList { s(u"s4") });
}

void RemoteListsTest::aDeleteIsSentAfterTheCheck()
{
    // RM-LISTS: a delete is shown at once (the list leaves the catalogue), and sent after getPlaylist.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
    QCOMPARE(nameOf(r, s(u"pl1")), s(u"(no list)"));
    QTRY_COMPARE(sentLog(r), (QStringList { s(u"getPlaylist pl1"), s(u"deletePlaylist pl1") }));
    QVERIFY(!onServer(r, s(u"pl1")));
}

void RemoteListsTest::aDeleteOfAChangedListIsNotSent()
{
    // RM-LISTS: the list changed on the server meanwhile: it is not deleted, and that is said; a sync shows it again.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY(!said.isEmpty());
    QCOMPARE(said.first().at(1).toString(), s(u"\"Mix\" changed on Navidrome meanwhile: it was not deleted."));
    QCOMPARE(sentLog(r), QStringList { s(u"getPlaylist pl1") });
    QVERIFY(onServer(r, s(u"pl1")));
    QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    QVERIFY(r.sync());
    QCOMPARE(listOf(r, s(u"pl1")), QStringList { s(u"s4") }); // the sync shows the server's list again
}

void RemoteListsTest::twoEditsMadeOfflineSendTheLast()
{
    // RM-LISTS: a newer edit of a list, made before the older is sent (none is on its way: the server is out of the
    // snapshot), replaces it and keeps the `changed` the older began from: one check, one createPlaylist, the last list.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2"), s(u"s3") }));
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(sentLog(r), (QStringList { s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix s2,s3") }));
}

void RemoteListsTest::copyToNavidromeMatchesByAlbumDiscAndTrack()
{
    // RM-LISTS, "Copy to Navidrome": a new server list of the songs matching local tracks by album, disc and track
    // (a missing disc is 1), in order; the count of the unmatched; none matching is refused.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    int unmatched = -1;
    QString error;
    const QList<LibraryTrack> tracks { local(s(u"Album 0"), QString(), s(u"4")), local(s(u"Nowhere"), s(u"1"), s(u"1")),
        local(s(u"Album 0"), s(u"1"), s(u"2")) };
    QVERIFY2(r.plays->copyToServer(s(u"n1"), s(u"Copy"), tracks, &unmatched, &error), qPrintable(error));
    QCOMPARE(unmatched, 1);
    QTRY_COMPARE(sentLog(r), QStringList { s(u"createPlaylist - Copy s3,s1") });
    QVERIFY(!r.plays->copyToServer(s(u"n1"), s(u"None"), { local(s(u"Nowhere"), s(u"1"), s(u"1")) }, &unmatched, &error));
    QCOMPARE(error, s(u"None of these songs is on Navidrome."));
    QCOMPARE(unmatched, 1);
}

void RemoteListsTest::editsAndPlaysGoInOneOrder()
{
    // RM-LISTS, RM-PLAYS: one queue: a play, a list edit, a rating, made while the server is not reached, are sent in
    // the order they were made.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(sentLog(r),
        (QStringList { s(u"scrobble s1"), s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix s2"), s(u"setRating s3 4") }));
}

void RemoteListsTest::aWaitingEditIsShownOverASync()
{
    // RM-LISTS, as RM-RATE: an edit still waiting is shown over what a sync says.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix 3"), { s(u"s4"), s(u"s4") }));
    QVERIFY(r.sync()); // the server still has s1, s2, s3
    QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s4"), s(u"s4") }));
    QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix 3"));
}

void RemoteListsTest::aSentEditIsNotSentAgain()
{
    // RM-LISTS, RM-PLAYS (round 4): the server took an edit whose row cannot be taken out (another writer holds the
    // file): one createPlaylist, and it is not waiting.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    const QStringList once { s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix s2") };
    QTRY_VERIFY(sentLog(r).size() >= 2);
    QTest::qWait(500);
    QCOMPARE(sentLog(r), once);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    hold.release();
    r.plays->sendWaiting();
    r.plays.reset();
    r.make(); // the next start finds nothing
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(sentLog(r), once);
}

void RemoteListsTest::aVersionNotSentIsNeverLost()
{
    // RM-LISTS (round 4): the list changed on the server, and the file is held when that is learnt: the version is not
    // said to be kept before it is, and it still waits. Once the file takes it: kept, and said, once.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY(!sentLog(r).isEmpty());
    QTest::qWait(300);
    QVERIFY(said.isEmpty());
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    hold.release();
    QTRY_COMPARE(said.size(), 1);
    QTest::qWait(500);
    QCOMPARE(said.size(), 1);
    const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n1"));
    QCOMPARE(kept.size(), 1);
    QCOMPARE(kept.first().songIds, QStringList { s(u"s2") });
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s4") });
}

void RemoteListsTest::aSecondEditFollowsTheFirstThoughTheFileIsHeld()
{
    // RM-LISTS (round 4): a second edit is made while the first is on its way, and the file is held when the first is
    // answered: the second still begins from the `changed` the server gave, and is sent, not taken for a conflict.
    // So is a third, made once the file is free.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s3") }));
    Hold hold(r.db()); // before any answer has come: nothing has run since
    QVERIFY(hold.ok);
    QStringList expected { s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix s2"), s(u"getPlaylist pl1"),
        s(u"createPlaylist pl1 Mix s3") };
    QTRY_VERIFY(sentLog(r).size() >= 4);
    QTest::qWait(300);
    QCOMPARE(sentLog(r), expected);
    hold.release();
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
    expected.append({ s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix s1") });
    QTRY_VERIFY(sentLog(r).size() >= 6);
    QTest::qWait(300);
    QCOMPARE(sentLog(r), expected);
    QVERIFY(said.isEmpty());
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemoteListsTest::aLongListIsEditedToo()
{
    // RM-LISTS, RM-SIZE: getPlaylist and createPlaylist answer with the whole list, far past a scrobble's few bytes (400
    // songs here, over 64 KiB): it is read (up to 16 MiB, as a sync reads it), and the edit is sent once.
    Rig r;
    r.before = [](FakeSubsonic &f) {
        f.playlists.first().songIds.clear();
        for (const FakeSubsonic::Song &song : std::as_const(f.songs))
            f.playlists.first().songIds.append(song.id);
    };
    QVERIFY(r.start(400));
    r.plays->setServers({ r.server() });
    QStringList turned = listOf(r, s(u"pl1"));
    QCOMPARE(turned.size(), 400);
    std::reverse(turned.begin(), turned.end());
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), turned));
    QTRY_VERIFY(sentLog(r).size() >= 2);
    QTest::qWait(500);
    QCOMPARE(sentLog(r), (QStringList { s(u"getPlaylist pl1"), s(u"createPlaylist pl1 Mix ") + turned.join(u',') }));
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, turned);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

QTEST_GUILESS_MAIN(RemoteListsTest)
#include "tst_remote_lists.moc"
