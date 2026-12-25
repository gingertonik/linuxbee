// LOCKED ACCEPTANCE TEST (N-8a round 2: what the review of round 1 found). Written by the reviewer of round 1, not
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

class RemoteListsReviewTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aCopyIsMadeOnceThoughItsAnswerIsLost();
    void aCopyIsMadeOnceThoughLinuxBeeClosed();
    void aSecondCopyOfTheSameNameIsMade();
    void anEditTheServerRefusesHoldsNothingBack_data();
    void anEditTheServerRefusesHoldsNothingBack();
    void noAnswerIsNotARefusal();
    void songsWithNewIdsAreMatchedAgain();
    void aVersionWhoseSongIsGoneIsKept();
    void aRenameReachesTheServer();
    void aListIsEmptied();
    void anEditTheServerHasIsNoConflict();
    void aChangeRightAfterARenameIsNotOverwritten();
    void anUnreadableRowEmptiesNothing();
    void anEditIsCarriedWhole();
    void anEditOfAListThatIsGoneIsKept();
};

namespace {

void rate(Rig &r) // a change behind the row under test
{
    QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
}
int ratings(const Rig &r)
{
    return int(r.fake.requestsTo(s(u"setRating")).size());
}
void newId(Rig &r, const QString &from, const QString &to)
{
    for (auto &song : r.fake.songs)
        if (song.id == from)
            song.id = to;
    for (auto &list : r.fake.playlists)
        for (QString &id : list.songIds)
            if (id == from)
                id = to;
}

}

void RemoteListsReviewTest::aCopyIsMadeOnceThoughItsAnswerIsLost()
{
    // RM-LISTS: one Copy is one list, though the server made it and its answer never came.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.fake.post = [](const FakeSubsonic::Request &) { return -1; };
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")) }));
    rate(r);
    QTRY_COMPARE(ratings(r), 1);
    QTest::qWait(600);
    QCOMPARE(r.fake.madeNew, 1);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemoteListsReviewTest::aCopyIsMadeOnceThoughLinuxBeeClosed()
{
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    r.fake.post = [](const FakeSubsonic::Request &) { return -4; }; // never answered
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")) }));
    QTRY_COMPARE(r.fake.madeNew, 1);
    r.plays.reset();
    r.fake.post = nullptr;
    r.make();
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QTest::qWait(300);
    QCOMPARE(r.fake.madeNew, 1);
}

void RemoteListsReviewTest::aSecondCopyOfTheSameNameIsMade()
{
    // a list of that name that was there before is not taken for this copy, though the first send never reached the
    // server and is made again
    Rig r;
    QVERIFY(r.start());
    int cuts = 1;
    r.fake.pre = [&cuts](const FakeSubsonic::Request &x) { return x.endpoint == QLatin1String("createPlaylist") && cuts-- > 0 ? -1 : 0; };
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Mix"), { local(s(u"Album 0"), {}, s(u"4")) }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(r.fake.madeNew, 1);
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Mix"), { local(s(u"Album 0"), {}, s(u"4")) }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(r.fake.madeNew, 2);
}

void RemoteListsReviewTest::anEditTheServerRefusesHoldsNothingBack_data()
{
    QTest::addColumn<int>("what");
    QTest::newRow("a replacement, error 50") << 0;
    QTest::newRow("a delete, error 50") << 1;
    QTest::newRow("a replacement, error 0") << 2;
    QTest::newRow("a copy, error 0") << 3;
    QTest::newRow("a getPlaylist with no changed") << 4;
}

void RemoteListsReviewTest::anEditTheServerRefusesHoldsNothingBack()
{
    // RM-LISTS, RM-PLAYS: an edit the server never takes leaves the queue, said (a version kept); what is behind it goes.
    QFETCH(int, what);
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    if (what == 1)
        QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
    else if (what == 3)
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")) }));
    else
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    countPlay(r, s(u"s1"));
    rate(r);
    r.fake.pre = [what](const FakeSubsonic::Request &x) {
        const bool writes = x.endpoint == QLatin1String("createPlaylist") || x.endpoint == QLatin1String("deletePlaylist");
        return writes ? (what < 2 ? 50 : what < 4 ? 9999 : 0) : 0; // 9999: error 0
    };
    if (what == 4)
        r.fake.reshape = [](const QString &endpoint, QJsonObject *body) {
            if (endpoint == QLatin1String("getPlaylist"))
                body->insert(QStringLiteral("playlist"), QJsonObject { { QStringLiteral("id"), QStringLiteral("pl1") } });
        };
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(ratings(r), 1);
    QCOMPARE(r.scrobbles().size(), 1);
    QCOMPARE(said.size(), 1);
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), what == 1 ? 0 : 1);
    QVERIFY(onServer(r, s(u"pl1")));
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
}

void RemoteListsReviewTest::noAnswerIsNotARefusal()
{
    // with no answer at all the edit waits, as a play does, however often it was tried
    Rig r;
    QVERIFY(r.start());
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QTRY_VERIFY(r.fake.requests.size() - r.mark >= 6); // whichever is asked first (N8A-LOCKS)
    QVERIFY(said.isEmpty());
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.fake.pre = nullptr;
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s2") });
}

void RemoteListsReviewTest::songsWithNewIdsAreMatchedAgain()
{
    // the server gives two songs new ids while the edit waits, and its list's `changed` stays: no song is dropped
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s4"), s(u"s2"), s(u"s1"), s(u"s2") }));
    QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"5")), local(s(u"Album 0"), {}, s(u"2")) }));
    newId(r, s(u"s4"), s(u"n4"));
    newId(r, s(u"s2"), s(u"n2"));
    QVERIFY(r.sync());
    const QStringList now { s(u"n4"), s(u"n2"), s(u"s1"), s(u"n2") };
    QCOMPARE(listOf(r, s(u"pl1")), now); // and shown under the ids they have
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, now);
    QCOMPARE(r.fake.playlists.last().songIds, (QStringList { s(u"n4"), s(u"s1") }));
}

void RemoteListsReviewTest::aVersionWhoseSongIsGoneIsKept()
{
    // a song of the edit is nowhere on the server: the edit is not sent short of it, but kept and said
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s4") }));
    rate(r);
    r.fake.songs.removeLast(); // s4
    QVERIFY(r.sync());
    r.mark = r.fake.requests.size();
    r.plays->setServers({ r.server() });
    r.plays->catalogueSynced(s(u"n1"));
    QTRY_COMPARE(ratings(r), 1);
    QCOMPARE(said.size(), 1);
    QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    QCOMPARE(r.plays->keptLists(s(u"n1")).first().songIds, (QStringList { s(u"s1"), s(u"s4") }));
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
}

void RemoteListsReviewTest::aRenameReachesTheServer()
{
    // Navidrome 0.65 reads no name in a createPlaylist with playlistId (core/playlists/playlists.go:155-170)
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Renamed"), { s(u"s1"), s(u"s2") }));
    QTRY_COMPARE(onServer(r, s(u"pl1"))->name, s(u"Renamed"));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2") }));
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Renamed"), { s(u"s3") })); // no conflict with himself
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s3") });
    QVERIFY(said.isEmpty());
}

void RemoteListsReviewTest::aListIsEmptied()
{
    // Navidrome 0.65 changes no song when createPlaylist names none (persistence/playlist_repository.go:135-138)
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), {}));
    QTRY_VERIFY(onServer(r, s(u"pl1"))->songIds.isEmpty());
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s3") }));
    QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s3") });
    QVERIFY(said.isEmpty());
}

void RemoteListsReviewTest::anEditTheServerHasIsNoConflict()
{
    // the answer to an edit is lost: the server has this very list, so nothing is said to have changed there
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    int answers = 0;
    r.fake.post = [&answers](const FakeSubsonic::Request &) { return answers++ ? 0 : -1; };
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(said.isEmpty());
    QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s2") });
}

void RemoteListsReviewTest::aChangeRightAfterARenameIsNotOverwritten()
{
    // someone else changes the list between the rename and the getPlaylist that reads its `changed`: the owner's next
    // edit meets a changed list
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QSignalSpy said(r.plays.get(), &Plays::listNotSent);
    bool once = false;
    r.fake.post = [&](const FakeSubsonic::Request &x) {
        if (!once && x.endpoint == QLatin1String("updatePlaylist")) {
            once = true;
            QTimer::singleShot(0, qApp, [&r] { r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") }); });
        }
        return 0;
    };
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Renamed"), { s(u"s1") }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(once);
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Renamed"), { s(u"s2") }));
    QTRY_COMPARE(said.size(), 1);
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s4") });
}

void RemoteListsReviewTest::anUnreadableRowEmptiesNothing()
{
    // a queued edit whose songs cannot be read is not sent (an empty edit would empty the list); what is behind it goes
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
    rate(r);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("rv-spoil"));
        db.setDatabaseName(r.db());
        QVERIFY(db.open());
        QVERIFY(QSqlQuery(db).exec(QStringLiteral("UPDATE pending SET listSongs = '[\"s2' WHERE kind = 3")));
    }
    QSqlDatabase::removeDatabase(QStringLiteral("rv-spoil"));
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(ratings(r), 1);
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s2"), s(u"s3") }));
    QCOMPARE(sentLog(r), QStringList { s(u"setRating s3 4") });
}

void RemoteListsReviewTest::anEditIsCarriedWhole()
{
    // the server removed and added again under a new name: a waiting edit goes with the plays, songs and all
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    r.plays.reset(); // not synced in this run: nothing is sent
    r.plays = std::make_unique<Plays>(r.remoteData(), [&r] { return QDateTime::fromMSecsSinceEpoch(r.nowMs, QTimeZone::UTC); });
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2"), s(u"s2") }));
    Server again = r.server();
    again.key = s(u"n2");
    r.plays->setServers({ again });
    r.plays->catalogueSynced(s(u"n2"));
    QTRY_VERIFY(r.plays->waiting(s(u"n2")).isEmpty() && !sentLog(r).isEmpty());
    QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s2"), s(u"s2") }));
}

void RemoteListsReviewTest::anEditOfAListThatIsGoneIsKept()
{
    // gone at the check, and gone between the check and the write: a version kept, said once, and no new list made
    for (const bool atWrite : { false, true }) {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        if (atWrite)
            r.fake.checked = [&r](const QString &) { r.fake.playlists.removeFirst(); };
        else
            r.fake.playlists.removeFirst();
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.fake.playlists.size(), 1);
        QCOMPARE(said.first().at(1).toString(),
            s(u"\"Mix\" changed on Navidrome meanwhile: your version is kept as \"") + Plays::keptListName(s(u"Mix")) + s(u"\"."));
    }
}

QTEST_GUILESS_MAIN(RemoteListsReviewTest)
#include "tst_remote_lists_review.moc"
