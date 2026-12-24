// LOCKED ACCEPTANCE TEST (N-8a round 2: the rulings of 12-24). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS, round 2), RM-PLAYS, and Navidrome v0.65.0's source (b2debbb).
#pragma GCC diagnostic ignored "-Wunused-function"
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
    QString name = QStringLiteral("lists-r2-hold");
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

class RemoteListsRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aCopyWithAGoneSongIsSentShortAndSaid();
    void aCopyWithNothingLeftIsKept();
    void aPlainHttpRefusalHoldsNothingBack_data();
    void aPlainHttpRefusalHoldsNothingBack();
    void aServerThatIsBusyIsNotARefusal_data();
    void aServerThatIsBusyIsNotARefusal();
    void keptVersionsAreCarried();
    void aNameThatIsEmptyIsRefused();
    void copyTellsAlbumsOfOneNameApart();
    void songsNavidromeHidesAreNotRemoved_data();
    void songsNavidromeHidesAreNotRemoved();
    void aSyncThatReadBeforeTheEditUndoesNothing();
    void anAnswerAboutAnotherListChangesNothing();
    void aChangeBeforeTheLastLookIsSeen();
};

void RemoteListsRound2Test::aCopyWithAGoneSongIsSentShortAndSaid()
{
    // RM-LISTS (round 2): between the Copy and its sending one of three songs left the server: the list is made of the
    // other two, in order, and that is said once.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"),
        { local(s(u"Album 0"), {}, s(u"5")), local(s(u"Album 0"), {}, s(u"3")), local(s(u"Album 0"), {}, s(u"1")) })); // s4, s2, s0
    r.fake.songs.removeAt(2);
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(r.fake.madeNew, 1);
    QCOMPARE(r.fake.playlists.last().songIds, (QStringList { s(u"s4"), s(u"s0") }));
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(), s(u"\"Copy\" was made on Navidrome without 1 song that is no longer there."));
    QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
}

void RemoteListsRound2Test::aCopyWithNothingLeftIsKept()
{
    // RM-LISTS (round 2): none of the copy's songs is left: no list is made; the version is kept, and said; what is
    // behind it goes.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"5")) })); // s4
    QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
    r.fake.songs.removeLast();
    QVERIFY(r.sync());
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(r.fake.madeNew, 0);
    QCOMPARE(r.fake.requestsTo(s(u"setRating")).size(), 1);
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(),
        s(u"\"Copy\" has songs that are no longer on Navidrome: your version is kept as \"") + Plays::keptListName(s(u"Copy")) + s(u"\"."));
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
}

void RemoteListsRound2Test::aPlainHttpRefusalHoldsNothingBack_data()
{
    QTest::addColumn<int>("status");
    QTest::newRow("400") << 400;
    QTest::newRow("413, a proxy: too large") << 413;
}

void RemoteListsRound2Test::aPlainHttpRefusalHoldsNothingBack()
{
    // RM-LISTS (round 2): an HTTP error that will not mend itself, with no Subsonic answer in it, counts as an answer:
    // after three the version is kept and said, and the rating behind it goes.
    QFETCH(int, status);
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
    int writes = 0;
    r.fake.pre = [&writes, status](const FakeSubsonic::Request &x) {
        return x.endpoint == QLatin1String("createPlaylist") ? (++writes, -status) : 0;
    };
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(r.fake.requestsTo(s(u"setRating")).size(), 1);
    QCOMPARE(writes, 3);
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(),
        s(u"Navidrome did not take \"Mix\": your version is kept as \"") + Plays::keptListName(s(u"Mix")) + s(u"\"."));
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
}

void RemoteListsRound2Test::aServerThatIsBusyIsNotARefusal_data()
{
    QTest::addColumn<int>("status");
    for (const int status : { 401, 403, 408, 429, 500, 502, 503 })
        QTest::newRow(qPrintable(QString::number(status))) << status;
}

void RemoteListsRound2Test::aServerThatIsBusyIsNotARefusal()
{
    // RM-LISTS (round 2): an HTTP answer that may mend itself (a proxy's log-in, a busy or broken server) is no
    // answer: the edit waits past three tries, nothing is kept or said, and it is sent when the server is well.
    QFETCH(int, status);
    Rig r;
    QVERIFY(r.start());
    r.plays->setRetryMs(50);
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    int asked = 0;
    r.fake.pre = [&asked, status](const FakeSubsonic::Request &) { return ++asked, -status; };
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QTRY_VERIFY(asked >= 6);
    QVERIFY(said.isEmpty());
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.fake.pre = nullptr;
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s2") });
    QVERIFY(said.isEmpty());
}

void RemoteListsRound2Test::keptVersionsAreCarried()
{
    // RM-LISTS (round 2): n1 has a kept version and nothing waiting; it is removed and its address added as n2: n2 has
    // the version, once, and n1 has it no more. A server at another address takes nothing.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2"), s(u"s2") }));
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    Server elsewhere = r.server();
    elsewhere.key = s(u"n3");
    elsewhere.address.setPath(s(u"/other"));
    r.plays->setServers({ elsewhere });
    QVERIFY(r.plays->keptLists(s(u"n3")).isEmpty());
    Server again = r.server();
    again.key = s(u"n2");
    for (int time = 0; time < 2; ++time) {
        r.plays->setServers({ again });
        const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n2"));
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().playlistId, s(u"pl1"));
        QCOMPARE(kept.first().name, Plays::keptListName(s(u"Mix")));
        QCOMPARE(kept.first().songIds, (QStringList { s(u"s2"), s(u"s2") }));
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    }
}

void RemoteListsRound2Test::aNameThatIsEmptyIsRefused()
{
    // RM-LISTS (round 2): an empty name, or one of spaces, for a copy or an edit is refused at the call.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    for (const QString &name : { QString(), s(u"  ") }) {
        QString error;
        QVERIFY(!r.plays->copyToServer(s(u"n1"), name, { local(s(u"Album 0"), {}, s(u"4")) }, nullptr, &error));
        QCOMPARE(error, s(u"A playlist needs a name."));
        error.clear();
        QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, { s(u"s2") }, &error));
        QCOMPARE(error, s(u"A playlist needs a name."));
    }
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix"));
    QTest::qWait(200);
    QCOMPARE(r.fake.requests.size(), r.mark);
}

void RemoteListsRound2Test::copyTellsAlbumsOfOneNameApart()
{
    // RM-LISTS (round 2): two albums of one name: the album artist decides when both sides have one (case aside), and
    // a song of another artist's album is counted as not matched. A local track with none is matched as before.
    Rig r;
    r.before = [](FakeSubsonic &f) {
        f.fill(4, 2); // Album 0: s0, s1; Album 1: s2, s3
        for (int i = 0; i < 4; ++i) {
            f.songs[i].album = s(u"Greatest Hits");
            f.songs[i].albumArtist = i < 2 ? s(u"Queen") : s(u"ABBA");
        }
        f.songs.removeAt(1); // only ABBA's has a track 2
        f.playlists.clear();
    };
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    const auto by = [](const char16_t *artist, const char16_t *track) {
        LibraryTrack t = local(s(u"Greatest Hits"), {}, s(track));
        if (artist)
            t.tags.fields.insert(s(u"Album Artist"), { s(artist) });
        return t;
    };
    int unmatched = -1;
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { by(u"Abba", u"1"), by(u"Queen", u"2"), by(u"Queen", u"1"), by(nullptr, u"2") }, &unmatched));
    QCOMPARE(unmatched, 1); // Queen's track 2
    QTRY_COMPARE(r.fake.madeNew, 1);
    QCOMPARE(r.fake.playlists.last().songIds, (QStringList { s(u"s2"), s(u"s0"), s(u"s3") }));
}

void RemoteListsRound2Test::songsNavidromeHidesAreNotRemoved_data()
{
    QTest::addColumn<bool>("emptied");
    QTest::newRow("an edit") << false;
    QTest::newRow("every song taken out") << true;
}

void RemoteListsRound2Test::songsNavidromeHidesAreNotRemoved()
{
    // RM-LISTS (round 2): getPlaylist leaves out the songs whose files are missing just then (a drive not mounted), and
    // a whole-list replacement would remove them. getPlaylists' songCount says there are more than it shows: nothing is
    // written, the version is kept, and that is said. With the files back an edit goes as ever.
    QFETCH(bool, emptied);
    Rig r;
    r.before = [](FakeSubsonic &f) { f.playlists[0].hidden = { s(u"s3") }; }; // in the list, its file missing
    QVERIFY(r.start());
    QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s2") }));
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), emptied ? QStringList() : QStringList { s(u"s1"), s(u"s2"), s(u"s4") }));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(said.first().at(1).toString(),
        s(u"\"Mix\" has songs whose files Navidrome cannot find just now: your version is kept as \"") + Plays::keptListName(s(u"Mix"))
            + s(u"\"."));
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    QVERIFY(r.fake.requestsTo(s(u"createPlaylist")).isEmpty());
    QVERIFY(r.fake.requestsTo(s(u"updatePlaylist")).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
    r.fake.playlists[0].hidden.clear();
    QVERIFY(r.sync());
    r.plays->catalogueSynced(s(u"n1"));
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s3"), s(u"s4") }));
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s3"), s(u"s4") }));
    QCOMPARE(said.size(), 1);
}

void RemoteListsRound2Test::aSyncThatReadBeforeTheEditUndoesNothing()
{
    // RM-LISTS (round 2): a sync read the list, the edit went to the server, and then the sync stored what it had read.
    // The catalogue shows the list as linuxBee wrote it, and the owner's next edit is no conflict. A list someone else
    // changed after ours is shown as theirs.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    FakeSubsonic late; // the server as that sync saw it
    QVERIFY(late.listen());
    late.songs = r.fake.songs;
    late.albums = r.fake.albums;
    late.playlists = r.fake.playlists;
    const QStringList first { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4") };
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix 2"), first)); // renamed too: two writes
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    {
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.db(), s(u"n1"), nullptr));
        Sync run({ s(u"n1"), late.url(), late.key }, &catalogue);
        QSignalSpy finished(&run, &Sync::finished);
        run.start();
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(catalogue.playlistSongs(s(u"pl1")).size(), 3);
    }
    r.plays->catalogueSynced(s(u"n1"));
    QCOMPARE(listOf(r, s(u"pl1")), first);
    QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix 2"));
    const QStringList second { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4"), s(u"s0") };
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix 2"), second));
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, second);
    QVERIFY(said.isEmpty());
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    r.fake.changeListElsewhere(s(u"pl1"), { s(u"s0") });
    QVERIFY(r.sync());
    r.plays->catalogueSynced(s(u"n1"));
    QCOMPARE(listOf(r, s(u"pl1")), QStringList { s(u"s0") });
}

void RemoteListsRound2Test::anAnswerAboutAnotherListChangesNothing()
{
    // RM-LISTS: getPlaylist answers with another list's id and the right `changed`: no write, and after three the
    // version is kept.
    Rig r;
    QVERIFY(r.start());
    r.fake.reshape = [](const QString &endpoint, QJsonObject *body) {
        if (endpoint != QLatin1String("getPlaylist"))
            return;
        QJsonObject list = body->value(QStringLiteral("playlist")).toObject();
        list.insert(QStringLiteral("id"), QStringLiteral("pl2"));
        body->insert(QStringLiteral("playlist"), list);
    };
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
    QVERIFY(r.fake.requestsTo(s(u"createPlaylist")).isEmpty());
}

void RemoteListsRound2Test::aChangeBeforeTheLastLookIsSeen()
{
    // RM-LISTS (round 2): someone else changes the list after getPlaylist was answered and before getPlaylists is: the
    // last look sees another `changed`, and nothing is written.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    r.fake.checked = [&r](const QString &) { r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") }); };
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s4") });
    QVERIFY(r.fake.requestsTo(s(u"createPlaylist")).isEmpty());
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
}

QTEST_GUILESS_MAIN(RemoteListsRound2Test)
#include "tst_remote_lists_r2.moc"
