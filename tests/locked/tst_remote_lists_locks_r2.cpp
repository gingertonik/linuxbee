// LOCKED ACCEPTANCE TEST (N8A-LOCKS, rounds 2 and 3: whose list it is). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed
// to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS, RM-PLAYS, RM-RATE), and Navidrome v0.65.0's source (b2debbb).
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

// Another program holds the file: nothing can be written to it until this lets go.
struct Hold {
    QString name = QStringLiteral("locks-hold");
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

// How often the server was asked to change a list.
int writes(const Rig &r)
{
    return int(r.fake.requestsTo(s(u"createPlaylist")).size() + r.fake.requestsTo(s(u"updatePlaylist")).size()
        + r.fake.requestsTo(s(u"deletePlaylist")).size());
}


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

class RemoteListsLocksR2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void someoneElsesRemovalIsNotWrittenOver_data()
    {
        QTest::addColumn<int>("what");
        QTest::addColumn<bool>("held");
        QTest::addColumn<bool>("emptied");
        QTest::addColumn<bool>("renamed");
        for (const int what : { -503, -1 })
            for (const bool held : { true, false })
                for (const bool emptied : { false, true })
                    for (const bool renamed : { false, true })
                        QTest::newRow(qPrintable(QStringLiteral("%1, %2, %3%4").arg(what).arg(QLatin1String(held ? "the file held at the look" : "a newer edit behind it"), QLatin1String(emptied ? "emptied" : "a song taken out"), QLatin1String(renamed ? ", renamed too" : "")))) << what << held << emptied << renamed;
    }
    void someoneElsesRemovalIsNotWrittenOver()
    {
        // His edit never reached the list, and someone else took songs out of it: that looks like his write come out short.
        // Their list stays, its name too, and his versions are kept.
        QFETCH(int, what);
        QFETCH(bool, held);
        QFETCH(bool, emptied);
        QFETCH(bool, renamed);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        const QString name = renamed ? s(u"New") : s(u"Mix");
        const QStringList theirs = emptied ? QStringList() : QStringList { s(u"s1"), s(u"s3") };
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4") };
        const QStringList newer { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4"), s(u"s0") };
        std::unique_ptr<Hold> hold;
        bool once = false;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (once || q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            once = true;
            r.fake.changeListElsewhere(s(u"pl1"), theirs);
            if (held)
                hold = std::make_unique<Hold>(r.db());
            else
                r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, newer);
            return what;
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), name, his));
        QTRY_VERIFY(once);
        QTest::qWait(700);
        const QStringList meanwhile = mix(r).songIds;
        const qsizetype quiet = said.size();
        if (hold)
            hold->release();
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(meanwhile, theirs);
        if (held)
            QCOMPARE(quiet, 0);
        QCOMPARE(mix(r).songIds, theirs);
        QCOMPARE(mix(r).name, s(u"Mix"));
        QCOMPARE(listOf(r, s(u"pl1")), theirs);
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix"));
        const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n1"));
        QCOMPARE(kept.size(), held ? 1 : 2);
        QCOMPARE(kept.first().songIds, his);
        QCOMPARE(kept.last().songIds, held ? his : newer);
        QCOMPARE(kept.last().name, Plays::keptListName(name));
        QCOMPARE(writes(r), 1);
        QCOMPARE(said.size(), held ? 1 : 2);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s0") })); // from theirs he goes on
        QTRY_COMPARE(mix(r).songIds, QStringList { s(u"s0") });
    }

    void aSongTakenOutWhoseFileIsMissingIsNotThoughtGone_data()
    {
        QTest::addColumn<bool>("renamed");
        QTest::newRow("the songs only") << false;
        QTest::newRow("renamed too") << true;
    }
    void aSongTakenOutWhoseFileIsMissingIsNotThoughtGone()
    {
        // His first edit was taken and its answer lost. He takes s2 out, and its file goes missing: the server shows the
        // list he asks for, and still has s2 in it (songCount). That is not his edit: it is kept, and said.
        QFETCH(bool, renamed);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.post = [&](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -1); };
        const QStringList first { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4") };
        const QStringList his { s(u"s1"), s(u"s3"), s(u"s4") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), first));
        QTRY_VERIFY(once);
        QTest::qWait(60); // in the wait: the next edit takes its place
        mix(r).hidden = { s(u"s2") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), renamed ? s(u"New") : s(u"Mix"), his));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(mix(r).songIds, first);
        QCOMPARE(mix(r).name, s(u"Mix"));
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).first().songIds, his);
        QCOMPARE(said.size(), 1);
    }

    void whatIsNotShortIsAChange_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("fewer songs, another among them") << 0;
        QTest::newRow("fewer songs, another order") << 1;
        QTest::newRow("his edit was never sent") << 2;
        QTest::newRow("a try counted at a check, then a restart") << 3;
    }
    void whatIsNotShortIsAChange()
    {
        // Said as a change on Navidrome, not as songs that Navidrome dropped.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s4") };
        const QStringList theirs = how == 0 ? QStringList { s(u"s1"), s(u"s0") } : how == 1 ? QStringList { s(u"s3"), s(u"s1") } : QStringList { s(u"s1"), s(u"s3") };
        bool once = false;
        if (how == 3) {
            r.fake.pre = [&once](const FakeSubsonic::Request &q) { return !once && q.endpoint == QLatin1String("getPlaylists") ? (once = true, 9999) : 0; };
            r.plays->setRetryMs(600000);
            r.plays->setServers({ r.server() });
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
            QTRY_VERIFY(once);
            QTest::qWait(150);
            r.fake.changeListElsewhere(s(u"pl1"), theirs);
            r.make();
        } else if (how == 2) {
            r.plays->setServers({});
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
            r.fake.changeListElsewhere(s(u"pl1"), theirs);
        } else {
            r.fake.pre = [&](const FakeSubsonic::Request &q) {
                if (once || q.endpoint != QLatin1String("createPlaylist"))
                    return 0;
                once = true;
                r.fake.changeListElsewhere(s(u"pl1"), theirs);
                return -503;
            };
        }
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.plays->setServers({ r.server() });
        if (how < 2)
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
        r.plays->sendWaiting();
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
        QCOMPARE(mix(r).songIds, theirs);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    }

    void aRefusalWhileTheFileIsHeldIsNotWrittenAgain()
    {
        // Error 50 at the first write, and the file cannot be written: not asked a second time, and said once it can be.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        std::unique_ptr<Hold> hold;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (!hold)
                hold = std::make_unique<Hold>(r.db());
            return 50;
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_VERIFY(hold);
        QTest::qWait(900);
        const int written = writes(r);
        const qsizetype quiet = said.size();
        hold->release();
        QCOMPARE(written, 1);
        QCOMPARE(quiet, 0);
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(writes(r), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
    }

    void aDeleteThatMetAChangeLeavesTheirList()
    {
        // He deletes a list someone else has changed: it is not deleted, theirs is shown, and a sync that read the list
        // before does not take it away.
        Rig r;
        QVERIFY(r.start());
        FakeSubsonic late;
        QVERIFY(late.listen());
        late.songs = r.fake.songs;
        late.albums = r.fake.albums;
        late.playlists = r.fake.playlists;
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") });
        QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(listOf(r, s(u"pl1")), QStringList { s(u"s4") });
        {
            Catalogue catalogue;
            QVERIFY(catalogue.open(r.db(), s(u"n1"), nullptr));
            Sync run({ s(u"n1"), late.url(), late.key }, &catalogue);
            QSignalSpy finished(&run, &Sync::finished);
            run.start();
            QTRY_COMPARE(finished.size(), 1);
        }
        r.plays->catalogueSynced(s(u"n1"));
        QCOMPARE(listOf(r, s(u"pl1")), QStringList { s(u"s4") });
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"Mix"));
        QVERIFY(onServer(r, s(u"pl1")));
    }

    void aCopyMadeTwiceIsSaid_data()
    {
        QTest::addColumn<bool>("late");
        QTest::newRow("the first is made after the second look") << true;
        QTest::newRow("the first is never made") << false;
    }
    void aCopyMadeTwiceIsSaid()
    {
        QFETCH(bool, late);
        Rig r;
        r.before = [](FakeSubsonic &f) { // an older one of that name is no copy
            FakeSubsonic::Playlist old;
            old.id = s(u"old");
            old.name = s(u"Copy");
            old.songIds = { s(u"s1") };
            f.playlists.append(old);
        };
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (++sent == 1)
                return -504;
            if (late) {
                FakeSubsonic::Playlist made;
                made.id = s(u"late");
                made.name = s(u"Copy");
                made.songIds = { s(u"s3") }; // track 4, as sent
                r.fake.playlists.append(made);
            }
            return 0;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), {}, s(u"4")) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 2);
        QCOMPARE(said.size(), late ? 1 : 0);
        if (late)
            QCOMPARE(said.first().at(1).toString(), s(u"\"Copy\" was made 2 times on Navidrome: the first answer came too late. Delete the ones you do not want."));
    }

    void aSongTakenOutAgainIsNotThoughtGone_data()
    {
        QTest::addColumn<bool>("renamed");
        QTest::addColumn<bool>("restart");
        for (const bool renamed : { false, true })
            for (const bool restart : { false, true })
                QTest::newRow(qPrintable(QStringLiteral("%1%2").arg(QLatin1String(renamed ? "renamed too" : "the songs only"), QLatin1String(restart ? ", after a restart" : "")))) << renamed << restart;
    }
    void aSongTakenOutAgainIsNotThoughtGone()
    {
        // (round 3) He adds s0, the server takes it and the answer is lost. He takes s0 out again: the waiting edit is then
        // the list it began from. s0's file goes missing: the server shows that very list, and counts one song more.
        QFETCH(bool, renamed);
        QFETCH(bool, restart);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        auto said = std::make_unique<QSignalSpy>(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.post = [&](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -1); };
        const QStringList with { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") };
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), with));
        QTRY_VERIFY(once);
        QTest::qWait(60); // in the wait: the next edit takes its place
        mix(r).hidden = { s(u"s0") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), renamed ? s(u"New") : s(u"Mix"), his));
        if (restart) {
            r.make();
            said = std::make_unique<QSignalSpy>(r.plays.get(), &Plays::listNotSent);
            r.plays->setServers({ r.server() });
            r.plays->sendWaiting();
        }
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(mix(r).songIds, with);
        QCOMPARE(mix(r).name, s(u"Mix"));
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).first().songIds, his);
        QCOMPARE(r.plays->keptLists(s(u"n1")).first().name, Plays::keptListName(renamed ? s(u"New") : s(u"Mix")));
        QCOMPARE(said->size(), 1);
    }

};

QTEST_GUILESS_MAIN(RemoteListsLocksR2Test)
#include "tst_remote_lists_locks_r2.moc"
