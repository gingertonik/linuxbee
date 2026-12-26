// LOCKED ACCEPTANCE TEST (N-8a round 3: the review of round 2, and the rulings of 12-24). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS, round 3), RM-PLAYS, and Navidrome v0.65.0's source (b2debbb).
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
#include <memory>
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
[[maybe_unused]] void unused()
{
    (void)&countPlay;
    (void)&aPlaylistFile;
    (void)&sentLog;
}
}

namespace {

// Sent as the owner's (or refused): the queue is empty again.
void sync(Rig &r)
{
    r.sync();
    r.plays->catalogueSynced(s(u"n1"));
}
FakeSubsonic::Playlist &mix(Rig &r)
{
    return r.fake.playlists[0];
}
QString changedWords(const QString &name)
{
    return s(u"\"") + name + s(u"\" changed on Navidrome meanwhile: your version is kept as \"") + Plays::keptListName(name) + s(u"\".");
}
void onFile(Rig &r, const QString &sql)
{
    const QString name = s(u"r3-file");
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), name);
        db.setDatabaseName(r.db());
        QVERIFY(db.open());
        QVERIFY(QSqlQuery(db).exec(sql));
    }
    QSqlDatabase::removeDatabase(name);
}
const QStringList kWhole { QStringLiteral("s1"), QStringLiteral("s0"), QStringLiteral("s2"), QStringLiteral("s3") };

}

class RemoteListsRound3Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aShortListIsNotEdited_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a song added") << 0;
        QTest::newRow("every song taken out") << 1;
        QTest::newRow("gone between the sync's two requests") << 3;
        QTest::newRow("a file made before the column, synced") << 4;
    }
    void aShortListIsNotEdited()
    {
        // The sync saw a list short of songs (getPlaylists counts more than getPlaylist shows): it is not changed, and
        // nothing is queued. The files back and synced, it is.
        QFETCH(int, how);
        Rig r;
        r.before = [how](FakeSubsonic &f) {
            f.playlists[0].songIds = kWhole;
            if (how != 3)
                f.playlists[0].hidden = { s(u"s0"), s(u"s3") };
        };
        if (how == 3)
            r.fake.pre = [&r](const FakeSubsonic::Request &q) {
                if (q.endpoint == QLatin1String("getPlaylist"))
                    mix(r).hidden = { s(u"s0"), s(u"s3") };
                return 0;
            };
        QVERIFY(r.start());
        r.fake.pre = nullptr;
        r.plays->setServers({ r.server() });
        if (how == 4) {
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"r3-old"));
                db.setDatabaseName(r.db());
                QVERIFY(db.open());
                QVERIFY(QSqlQuery(db).exec(s(u"ALTER TABLE playlists DROP COLUMN partial")));
            }
            QSqlDatabase::removeDatabase(s(u"r3-old"));
            QVERIFY(r.sync()); // it completes, and the file has the column again
            r.plays->catalogueSynced(s(u"n1"));
        }
        QString error;
        QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), how == 1 ? QStringList() : QStringList { s(u"s1"), s(u"s4") }, &error));
        QCOMPARE(error, s(u"Some songs of \"Mix\" cannot be found on Navidrome just now, so it cannot be changed. Sync again when their files are back, or have been removed for good under Missing Files in Navidrome's settings."));
        QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s2") }));
        mix(r).hidden.clear();
        sync(r);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s4") }));
        QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s1"), s(u"s4") }));
    }

    void hiddenSongsComeBackBeforeTheSend_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("a file synced before the column") << 0;
        QTest::newRow("someone added two songs as the sync read") << 1;
        QTest::newRow("an edit queued by older code") << 2;
    }
    void hiddenSongsComeBackBeforeTheSend()
    {
        // The three ways round the refusal: the edit is queued from a short list, and the files are back when it is
        // sent. `changed` is the one it began from; the server shows other songs than the owner saw: kept, not sent.
        QFETCH(int, how);
        Rig r;
        r.before = [how](FakeSubsonic &f) {
            f.playlists[0].songIds = kWhole;
            if (how != 1)
                f.playlists[0].hidden = { s(u"s0"), s(u"s3") };
        };
        if (how == 1)
            r.fake.pre = [&r](const FakeSubsonic::Request &q) {
                if (q.endpoint == QLatin1String("getPlaylist") && mix(r).hidden.isEmpty()) {
                    mix(r).hidden = { s(u"s0"), s(u"s3") };
                    mix(r).songIds += { s(u"s4"), s(u"s4") };
                }
                return 0;
            };
        QVERIFY(r.start());
        r.fake.pre = nullptr;
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        auto on = [&r](const QString &sql) {
            const QString name = s(u"r3");
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), name);
                db.setDatabaseName(r.db());
                QVERIFY(db.open());
                QSqlQuery(db).exec(sql); // a tree without the column refuses; nothing to do then
            }
            QSqlDatabase::removeDatabase(name);
        };
        if (how != 1)
            on(how == 0 ? s(u"ALTER TABLE playlists DROP COLUMN partial") : s(u"UPDATE playlists SET partial = 0"));
        const QStringList server = mix(r).songIds;
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), listOf(r, s(u"pl1")) + QStringList { s(u"s4") }));
        if (how == 2)
            on(s(u"UPDATE pending SET listBase = NULL"));
        mix(r).hidden.clear();
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, server);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(said.size(), 1);
    }

    void theirListIsShownAtOnce_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("theirs has other songs") << 0;
        QTest::newRow("the owner had deleted it") << 1;
        QTest::newRow("theirs was a rename") << 2;
        QTest::newRow("both were renames") << 3;
        QTest::newRow("put in another order, no changed moved") << 4;
    }
    void theirListIsShownAtOnce()
    {
        // An edit waits, someone else changes the list, a sync shows the edit over theirs, and the edit is kept as a
        // conflict. The catalogue then shows theirs, with no sync between, and the owner goes on from that.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        const QStringList his = how == 3 ? mix(r).songIds : QStringList { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") };
        if (how == 1)
            QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        else
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), how == 3 ? s(u"His") : s(u"Mix"), his));
        const QStringList theirs = how == 2 || how == 3 ? mix(r).songIds : how == 4 ? QStringList { s(u"s3"), s(u"s2"), s(u"s1") } : QStringList { s(u"s4"), s(u"s2") };
        if (how == 4)
            mix(r).songIds = theirs;
        else
            r.fake.changeListElsewhere(s(u"pl1"), theirs);
        const QString name = how == 2 || how == 3 ? s(u"Theirs") : s(u"Mix");
        mix(r).name = name;
        r.plays->setServers({ r.server() });
        if (how != 4)
            sync(r);
        else
            r.plays->sendWaiting();
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(listOf(r, s(u"pl1")), theirs);
        QCOMPARE(nameOf(r, s(u"pl1")), name);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), how == 1 ? 0 : 1);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, theirs + QStringList { s(u"s1") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, theirs + QStringList { s(u"s1") });
        QCOMPARE(said.size(), 1);
    }

    void aNewerEditStaysShown()
    {
        // Two edits: the first is on its way when the second is made, and meets a changed list. The second still waits:
        // the catalogue shows it, not theirs, until it is answered too.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
        r.fake.delayMs = 300;
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
        QTest::qWait(50);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s2") }));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s2") }));
        QTRY_COMPARE(said.size(), 2);
        QCOMPARE(listOf(r, s(u"pl1")), QStringList { s(u"s4") });
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 2);
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s4") });
    }

    void aCatalogueThatShowsAnotherListOverwritesNothing_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("other songs, an edit") << 0;
        QTest::newRow("other songs, a delete") << 1;
        QTest::newRow("another name") << 2;
    }
    void aCatalogueThatShowsAnotherListOverwritesNothing()
    {
        // However it came about, the catalogue has the server's `changed` and not its list: what the owner does from
        // there is not sent over a list he did not see.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        onFile(r, how == 2 ? s(u"UPDATE playlists SET name = 'Other' WHERE id = 'pl1'") : s(u"DELETE FROM playlist_songs WHERE playlistId = 'pl1' AND position = 2"));
        const QStringList server = mix(r).songIds;
        if (how == 1)
            QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        else
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), nameOf(r, s(u"pl1")), listOf(r, s(u"pl1")) + QStringList { s(u"s4") }));
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_COMPARE(said.size(), 1);
        QVERIFY(onServer(r, s(u"pl1")));
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, server);
        QCOMPARE(onServer(r, s(u"pl1"))->name, s(u"Mix"));
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), how == 1 ? 0 : 1);
    }

    void aShortListMayBeDeleted_data()
    {
        QTest::addColumn<bool>("back");
        QTest::newRow("its files still missing") << false;
        QTest::newRow("its files back: not the list he saw") << true;
    }
    void aShortListMayBeDeleted()
    {
        QFETCH(bool, back);
        Rig r;
        r.before = [](FakeSubsonic &f) {
            f.playlists[0].songIds = kWhole;
            f.playlists[0].hidden = { s(u"s0"), s(u"s3") };
        };
        QVERIFY(r.start());
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        if (back)
            mix(r).hidden.clear();
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(onServer(r, s(u"pl1")) != nullptr, back);
        QCOMPARE(said.size(), back ? 1 : 0);
        QCOMPARE(listOf(r, s(u"pl1")), back ? kWhole : QStringList());
    }

    void aListFoundShortAtTheSendIsNotedSo()
    {
        // Whole at the sync, songs hidden at the send: kept and said (round 2); and the next edit is refused at the call.
        Rig r;
        QVERIFY(r.start());
        mix(r).hidden = { s(u"s3") };
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s2") }));
        QString error;
        QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }, &error));
        QVERIFY(error.startsWith(s(u"Some songs of \"Mix\" cannot be found on Navidrome just now")));
    }

    void aWriteThatComesOutShortIsSaid_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("one song gone since the sync") << 1;
        QTest::newRow("two gone") << 2;
        QTest::newRow("renamed too") << 3;
        QTest::newRow("a song whose file is missing") << 4;
        QTest::newRow("the file held at the answer") << 5;
        QTest::newRow("renamed too, the new name taken at the second try") << 6;
    }
    void aWriteThatComesOutShortIsSaid()
    {
        // playlist_repository.go:310-326: an id Navidrome no longer holds is dropped, and it answers ok. The answer holds
        // the list: the version is kept, and how many are missing is said. The next edit goes on from what is there.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        const QString name = how == 3 || how == 6 ? s(u"New") : s(u"Mix");
        const QStringList his { s(u"s1"), s(u"s4"), s(u"s2"), s(u"s0") };
        const QStringList there = how == 2 ? QStringList { s(u"s1"), s(u"s2") } : QStringList { s(u"s1"), s(u"s2"), s(u"s0") };
        std::unique_ptr<QSqlDatabase> held;
        auto letGo = [&held] {
            if (held) {
                held->close();
                held.reset();
                QSqlDatabase::removeDatabase(s(u"r3-hold"));
            }
        };
        if (how == 4) {
            r.fake.pre = [&r](const FakeSubsonic::Request &q) {
                if (q.endpoint == QLatin1String("createPlaylist"))
                    mix(r).hidden = { s(u"s4") };
                return 0;
            };
        } else {
            r.fake.songs.removeLast(); // s4
            if (how == 2)
                r.fake.songs.removeFirst(); // s0
        }
        bool once = false;
        if (how == 6)
            r.fake.pre = [&once](const FakeSubsonic::Request &q) { return once || q.endpoint != QLatin1String("updatePlaylist") ? 0 : (once = true, -503); };
        if (how == 5)
            r.fake.post = [&](const FakeSubsonic::Request &) {
                if (!held && r.fake.requestsTo(s(u"createPlaylist")).size() == 1) {
                    held = std::make_unique<QSqlDatabase>(QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"r3-hold")));
                    held->setDatabaseName(r.db());
                    if (held->open())
                        QSqlQuery(*held).exec(s(u"BEGIN IMMEDIATE"));
                }
                return 0;
            };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, his));
        if (how == 5) {
            QTRY_VERIFY(held);
            QTest::qWait(400);
            const bool quiet = said.isEmpty();
            letGo();
            QVERIFY(quiet); // not said to be kept before it is
        }
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(),
            s(how == 2 ? u"Navidrome shows \"%1\" without 2 of its songs: your version is kept as \"%2\"." : u"Navidrome shows \"%1\" without 1 of its songs: your version is kept as \"%2\".")
                .arg(name, Plays::keptListName(name)));
        const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n1"));
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().songIds, his);
        QCOMPARE(kept.first().name, Plays::keptListName(name));
        QCOMPARE(onServer(r, s(u"pl1"))->name, name);
        QCOMPARE(listOf(r, s(u"pl1")), there);
        QCOMPARE(nameOf(r, s(u"pl1")), name);
        if (how == 4)
            return; // the next edit is held back by the hidden song (round 2)
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, there);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, { s(u"s2"), s(u"s1") }));
        QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s2"), s(u"s1") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(said.size(), 1);
    }

    void aCopyThatComesOutShortIsSaid_data()
    {
        QTest::addColumn<bool>("lost");
        QTest::newRow("answered") << false;
        QTest::newRow("the answer lost, found at the next try") << true;
    }
    void aCopyThatComesOutShortIsSaid()
    {
        QFETCH(bool, lost);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.songs.removeLast(); // s4
        bool once = !lost;
        r.fake.post = [&once](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -1); };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")), local(s(u"Album 0"), {}, s(u"5")) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.fake.madeNew, 1);
        QTRY_COMPARE(said.size(), 1); // (LISTS-COUNT) said after one request more
        QCOMPARE(said.first().at(1).toString(), s(u"\"Copy\" was made on Navidrome without 1 song that is no longer there."));
    }

    void aNameNotTakenIsSaidSo_data()
    {
        QTest::addColumn<bool>("songsToo");
        QTest::newRow("new songs and a new name") << true;
        QTest::newRow("a new name only") << false;
    }
    void aNameNotTakenIsSaidSo()
    {
        // The songs went, the name is refused: nothing is left to keep, and what is said is so.
        QFETCH(bool, songsToo);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.pre = [](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("updatePlaylist") ? 50 : 0; };
        const QStringList his = songsToo ? QStringList { s(u"s4"), s(u"s1") } : mix(r).songIds;
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"New"), his));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), s(u"The songs of \"Mix\" are on Navidrome, but it did not take the new name \"New\"."));
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, his);
        QCOMPARE(listOf(r, s(u"pl1")), his);
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix"));
        onFile(r, s(u"UPDATE playlists SET changed = '2026-12-09T03:00:00Z' WHERE id = 'pl1'")); // a sync that read it before
        r.plays->catalogueSynced(s(u"n1"));
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix"));
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") })); // and the next edit is no conflict
        QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s2") });
        QCOMPARE(said.size(), 1);
    }

    void aBrokenServerAtTheWriteIsAnAnswer_data()
    {
        QTest::addColumn<QString>("endpoint");
        QTest::addColumn<int>("status");
        QTest::newRow("createPlaylist 500") << s(u"createPlaylist") << 500;
        QTest::newRow("createPlaylist 504") << s(u"createPlaylist") << 504;
        QTest::newRow("updatePlaylist 502") << s(u"updatePlaylist") << 502;
        QTest::newRow("deletePlaylist 500") << s(u"deletePlaylist") << 500;
    }
    void aBrokenServerAtTheWriteIsAnAnswer()
    {
        // The check was answered, the write is not taken: after three the edit ends, and the rating behind it goes.
        QFETCH(QString, endpoint);
        QFETCH(int, status);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        if (endpoint == QLatin1String("deletePlaylist"))
            QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        else // an emptied list goes by updatePlaylist
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), endpoint == QLatin1String("updatePlaylist") ? QStringList() : QStringList { s(u"s2") }));
        QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
        r.fake.pre = [endpoint, status](const FakeSubsonic::Request &q) { return q.endpoint == endpoint ? -status : 0; };
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_COMPARE(r.fake.requestsTo(s(u"setRating")).size(), 1);
        QCOMPARE(r.fake.requestsTo(endpoint).size(), 3);
        QCOMPARE(said.size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), endpoint == QLatin1String("deletePlaylist") ? 0 : 1);
    }

    void aWriteTakenAndAnsweredBrokenIsNoRefusal()
    {
        // The list was written, and a proxy answers 504: the next check finds it there. Nothing is said, nothing made twice.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.post = [&once](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -504); };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QVERIFY(said.isEmpty());
        QCOMPARE(r.fake.requestsTo(s(u"createPlaylist")).size(), 1);
    }

    void theTriesAreCountedOverRestarts()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        r.fake.pre = [](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("createPlaylist") ? 9999 : 0; };
        for (int run = 1; run <= 3; ++run) {
            r.make();
            QSignalSpy said(r.plays.get(), &Plays::listNotSent);
            r.plays->setRetryMs(600000); // one try a run
            r.plays->setServers({ r.server() });
            r.plays->sendWaiting();
            QTRY_COMPARE(r.fake.requestsTo(s(u"createPlaylist")).size(), run);
            QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), run == 3 ? 0 : 1);
            QTest::qWait(100);
            QCOMPARE(said.size(), run == 3 ? 1 : 0);
        }
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    }

    void aCountThatIsNotThereIsNotBelieved()
    {
        // getPlaylists gives no songCount: whether songs are hidden cannot be told, so nothing is written.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.reshape = [](const QString &endpoint, QJsonObject *body) {
            if (endpoint != QLatin1String("getPlaylists"))
                return;
            QJsonArray lists = body->value(QStringLiteral("playlists")).toObject().value(QStringLiteral("playlist")).toArray();
            for (qsizetype i = 0; i < lists.size(); ++i) {
                QJsonObject list = lists.at(i).toObject();
                list.remove(QStringLiteral("songCount"));
                lists.replace(i, list);
            }
            body->insert(QStringLiteral("playlists"), QJsonObject { { QStringLiteral("playlist"), lists } });
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_COMPARE(said.size(), 1);
        QVERIFY(r.fake.requestsTo(s(u"createPlaylist")).isEmpty());
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    }

    void aDeletedListDoesNotComeBack()
    {
        // A sync read the list before its delete went, and stores it after.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        FakeSubsonic late; // the server as that sync saw it
        QVERIFY(late.listen());
        late.songs = r.fake.songs;
        late.albums = r.fake.albums;
        late.playlists = r.fake.playlists;
        QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QVERIFY(!onServer(r, s(u"pl1")));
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
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"(no list)"));
    }

    void keptVersionsAreCarriedInOneStep_data()
    {
        QTest::addColumn<bool>("refuses");
        QTest::newRow("the old file is being read") << false;
        QTest::newRow("the old file refuses the removal only") << true;
    }
    void keptVersionsAreCarriedInOneStep()
    {
        // The old server's file gives nothing up when its address is added again: so nothing may have been put in the new
        // one. Once it does: there, once. (A reader stops every commit over both files; the trigger only the removal, so
        // that a copy committed before it would be seen.)
        QFETCH(bool, refuses);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_COMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        Server again = r.server();
        again.key = s(u"n2");
        bool reading = refuses;
        if (refuses) {
            onFile(r, s(u"CREATE TRIGGER no_removal BEFORE DELETE ON kept_lists BEGIN SELECT RAISE(ABORT, 'no'); END"));
            r.plays->setServers({ again });
        } else {
            QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"r3-read"));
            db.setDatabaseName(r.db());
            QVERIFY(db.open());
            QSqlQuery query(db);
            reading = query.exec(s(u"BEGIN")) && query.exec(s(u"SELECT songs FROM kept_lists")) && query.next();
            r.plays->setServers({ again });
            query.finish();
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"r3-read"));
        QVERIFY(reading);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n2")).size(), 0);
        if (refuses)
            onFile(r, s(u"DROP TRIGGER no_removal"));
        r.plays->setServers({ again });
        QCOMPARE(r.plays->keptLists(s(u"n2")).size(), 1);
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    }

    void aKeyRefusedInAListsRequestIsAskedNothingMore()
    {
        // RM-AUTH: each refused request counts towards Navidrome's lockout.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        const qsizetype before = r.fake.requests.size();
        r.fake.authError = 40;
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_COMPARE(r.fake.requests.size(), before + 1);
        QTest::qWait(100);
        r.plays->sendWaiting();
        QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 4));
        QTest::qWait(500);
        QCOMPARE(r.fake.requests.size(), before + 1);
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 2);
    }

    void aChangeThatMovesNoChangedIsSeen_data()
    {
        QTest::addColumn<QStringList>("now");
        QTest::newRow("put in another order on Navidrome's page") << QStringList { s(u"s3"), s(u"s1"), s(u"s2") };
        QTest::newRow("a song given another's id") << QStringList { s(u"s1"), s(u"s4"), s(u"s3") };
    }
    void aChangeThatMovesNoChangedIsSeen()
    {
        // persistence/playlist_track_repository.go Reorder and mediafile_repository.go ReassignReferences (v0.65.0) touch
        // no updated_at: `changed` is as it was, the list is not. (A list synced since is shown so, and edited.)
        QFETCH(QStringList, now);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        mix(r).songIds = now;
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") }));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, now);
        sync(r);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), now + QStringList { s(u"s0") }));
        QTRY_COMPARE(onServer(r, s(u"pl1"))->songIds, now + QStringList { s(u"s0") });
    }

    void editsInARowAreNoConflict()
    {
        // The list an edit began from follows linuxBee's own writes: behind one on its way, renamed, emptied, filled.
        Rig r;
        QVERIFY(r.start());
        r.fake.delayMs = 20;
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        const std::pair<QString, QStringList> steps[] = { { s(u"Mix"), { s(u"s2") } }, { s(u"New"), { s(u"s2"), s(u"s3") } }, { s(u"New"), {} }, { s(u"Newer"), { s(u"s4"), s(u"s4") } }, { s(u"Mix"), { s(u"s0") } } };
        for (const int wait : { 0, 45, 400 }) {
            for (const auto &[name, songs] : steps) {
                QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, songs));
                QTest::qWait(wait);
            }
            QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
            QCOMPARE(onServer(r, s(u"pl1"))->songIds, QStringList { s(u"s0") });
            QCOMPARE(onServer(r, s(u"pl1"))->name, s(u"Mix"));
        }
        QVERIFY(said.isEmpty());
    }

    void aRestoredServerIsShown()
    {
        // The server is put back to a copy made before an edit: a remembered `changed`. The sync that stores it may have
        // read it before the edit; the one after it cannot have, and shows it.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        const FakeSubsonic::Playlist backup = mix(r);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s4") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        mix(r) = backup;
        sync(r);
        sync(r);
        QCOMPARE(listOf(r, s(u"pl1")), backup.songIds);
    }

    void aRenameWhoseFirstAnswerIsLostGoesOn()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.post = [&once](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -1); };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"New"), { s(u"s3"), s(u"s4") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(onServer(r, s(u"pl1"))->name, s(u"New"));
        QCOMPARE(onServer(r, s(u"pl1"))->songIds, (QStringList { s(u"s3"), s(u"s4") }));
        QVERIFY(said.isEmpty());
    }

    void anothersListIsNotTheCopy()
    {
        // The first send of a copy came to nothing (500), and another user made a public list of that name meanwhile.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        bool once = false;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (once || q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            once = true;
            FakeSubsonic::Playlist other;
            other.id = s(u"theirs");
            other.name = s(u"Copy");
            other.readonly = true;
            r.fake.playlists.append(other);
            return -500;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.fake.madeNew, 1);
    }
};

QTEST_GUILESS_MAIN(RemoteListsRound3Test)
#include "tst_remote_lists_r3.moc"
