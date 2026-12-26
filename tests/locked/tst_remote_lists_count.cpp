// LOCKED ACCEPTANCE TEST (LISTS-COUNT: what Navidrome's counts of a list say, and what they do not). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong
// is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS), and Navidrome v0.65.0's source (b2debbb), as named in the fake.
#pragma GCC diagnostic ignored "-Wunused-function"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QUrlQuery>
#include <QtTest>

#include <algorithm>
#include <functional>
#include <dlfcn.h>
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

namespace {

// SQLite asks this before every table, column and PRAGMA a statement uses, on every connection of the process; true
// refuses it, and the statement fails. Set only while a row needs it.
constexpr int kPragma = 19, kRead = 20; // SQLITE_PRAGMA (its name, its argument), SQLITE_READ (table, column)
constexpr int kSelect = 21; // SQLITE_SELECT: once a SELECT, those inside others too
std::function<bool(int action, const QByteArray &a, const QByteArray &b)> refuse;

quintptr asking = 0; // which connection asks, counted from the first one opened

int authorize(void *which, int action, const char *a, const char *b, const char *, const char *)
{
    asking = reinterpret_cast<quintptr>(which);
    return refuse && refuse(action, a, b) ? 1 : 0; // SQLITE_DENY
}

quintptr opened = 0;

int onOpen(void *db, const char **, const void *)
{
    using Set = int (*)(void *, int (*)(void *, int, const char *, const char *, const char *, const char *), void *);
    if (const auto set = reinterpret_cast<Set>(dlsym(dlopen("libsqlite3.so.0", RTLD_NOW), "sqlite3_set_authorizer")))
        set(db, authorize, reinterpret_cast<void *>(++opened));
    return 0;
}

bool askBeforeEveryStatement()
{
    using Auto = int (*)(void (*)());
    void *lib = dlopen("libsqlite3.so.0", RTLD_NOW);
    const auto add = lib ? reinterpret_cast<Auto>(dlsym(lib, "sqlite3_auto_extension")) : nullptr;
    return add && add(reinterpret_cast<void (*)()>(onOpen)) == 0;
}

}

namespace {

// One request to the fake, as any client would send it; the answer's `subsonic-response`.
QJsonObject ask(Rig &r, const QString &endpoint, const QString &id = {})
{
    QNetworkAccessManager network;
    QNetworkRequest request(QUrl(r.fake.url().toString() + s(u"/rest/") + endpoint));
    request.setHeader(QNetworkRequest::ContentTypeHeader, s(u"application/x-www-form-urlencoded"));
    QUrlQuery form { { s(u"apiKey"), r.fake.key }, { s(u"v"), s(u"1.16.1") }, { s(u"c"), s(u"test") }, { s(u"f"), s(u"json") } };
    if (!id.isEmpty())
        form.addQueryItem(s(u"id"), id);
    const std::unique_ptr<QNetworkReply> reply(network.post(request, form.toString(QUrl::FullyEncoded).toUtf8()));
    QSignalSpy finished(reply.get(), &QNetworkReply::finished);
    if (!finished.wait(5000))
        return {};
    return QJsonDocument::fromJson(reply->readAll()).object().value(s(u"subsonic-response")).toObject();
}

int asked(const Rig &r, const QString &endpoint)
{
    int n = 0;
    for (qsizetype i = r.mark; i < r.fake.requests.size(); ++i)
        n += r.fake.requests.at(i).endpoint == endpoint ? 1 : 0;
    return n;
}

// Track 4 of Album 0 is s3, track 5 is s4.
LibraryTrack track(int n)
{
    return local(s(u"Album 0"), {}, QString::number(n));
}

void putList(Rig &r, const QString &id, const QString &name, const QStringList &songs)
{
    FakeSubsonic::Playlist made;
    made.id = id;
    made.name = name;
    made.songIds = songs;
    r.fake.playlists.append(made);
}

int copies(const Rig &r)
{
    int n = 0;
    for (const FakeSubsonic::Playlist &p : r.fake.playlists)
        n += p.name == QLatin1String("Copy") ? 1 : 0;
    return n;
}

}

class RemoteListsCountTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
        QVERIFY(askBeforeEveryStatement());
    }
    void cleanup() { refuse = nullptr; }

    void theFakeCountsAsNavidromeDoes()
    {
        // v0.65.0: getPlaylists tells the songs of the list, getPlaylist the songs it shows (the lines are named in the fake).
        Rig r;
        QVERIFY(r.start());
        mix(r).hidden = { s(u"s2") };
        const QJsonArray all = ask(r, s(u"getPlaylists")).value(s(u"playlists")).toObject().value(s(u"playlist")).toArray();
        QCOMPARE(all.at(0).toObject().value(s(u"songCount")).toInt(), 3);
        const QJsonObject one = ask(r, s(u"getPlaylist"), s(u"pl1")).value(s(u"playlist")).toObject();
        QCOMPARE(one.value(s(u"songCount")).toInt(), 2);
        QCOMPARE(one.value(s(u"entry")).toArray().size(), 2);
        QCOMPARE(one.value(s(u"changed")).toString(), all.at(0).toObject().value(s(u"changed")).toString());
    }

    void aCopyIsSaidToLackOnlyWhatIsGone_data()
    {
        QTest::addColumn<bool>("told");
        QTest::newRow("getPlaylists counts it") << true;
        QTest::newRow("getPlaylists is not answered") << false;
    }
    void aCopyIsSaidToLackOnlyWhatIsGone()
    {
        // Of three songs one has left the server and one has its file missing. The first is not in the list, the second is.
        // With no count it cannot be told which, and it is not said to be gone.
        QFETCH(bool, told);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.songs.removeLast(); // s4
        bool made = false;
        r.fake.post = [&](const FakeSubsonic::Request &) {
            r.fake.playlists.last().hidden = { s(u"s3") };
            made = true;
            return 0;
        };
        r.fake.pre = [&](const FakeSubsonic::Request &q) { return !told && made && q.endpoint == QLatin1String("getPlaylists") ? -500 : 0; };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(2), track(4), track(5) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(r.fake.madeNew, 1);
        QCOMPARE(said.first().at(1).toString(),
            told ? s(u"\"Copy\" was made on Navidrome without 1 song that is no longer there.") : s(u"\"Copy\" was made on Navidrome, which shows it without 2 of its songs."));
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 3)); // and the queue goes on
        QTRY_COMPARE(asked(r, s(u"setRating")), 1);
    }

    void aWholeCopyAsksNothingMore()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(2), track(4) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(asked(r, s(u"getPlaylists")), 1);
        QCOMPARE(asked(r, s(u"getPlaylist")), 0);
    }

    void aConflictWithHiddenSongsIsShownShort()
    {
        // Someone else changed the list, and one of its songs has its file missing: the owner has not seen that song, so his
        // next edit is refused at the call.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.changeListElsewhere(s(u"pl1"), { s(u"s1"), s(u"s2"), s(u"s4") });
        mix(r).hidden = { s(u"s2") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s3") }));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
        QCOMPARE(listOf(r, s(u"pl1")), (QStringList { s(u"s1"), s(u"s4") }));
        QString error;
        QVERIFY(!r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }, &error));
        QVERIFY2(error.startsWith(s(u"Some songs of \"Mix\" cannot be found on Navidrome just now")), qPrintable(error));
        QCOMPARE(writes(r), 0);
        mix(r).hidden.clear();
        sync(r);
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1") }));
        QTRY_COMPARE(mix(r).songIds, QStringList { s(u"s1") });
    }

    void withNoCountAnEditIsNotCalledTaken_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("no songCount") << 0;
        QTest::newRow("songCount is null") << 1;
        QTest::newRow("songCount is a text") << 2;
        QTest::newRow("the list is not named") << 3;
    }
    void withNoCountAnEditIsNotCalledTaken()
    {
        // He adds s0; the server takes it and the answer is lost. He takes s0 out again, and its file goes missing: the server
        // shows the very list he asks for. A server that tells no count cannot be believed that it is.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.post = [&](const FakeSubsonic::Request &) { return once ? 0 : (once = true, -1); };
        const QStringList with { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") };
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), with));
        QTRY_VERIFY(once);
        QTest::qWait(60); // in the wait: the next edit takes its place
        mix(r).hidden = { s(u"s0") };
        r.fake.reshape = [how](const QString &endpoint, QJsonObject *body) {
            if (endpoint != QLatin1String("getPlaylists"))
                return;
            QJsonObject lists = body->value(QStringLiteral("playlists")).toObject();
            QJsonArray all = lists.value(QStringLiteral("playlist")).toArray();
            QJsonObject list = all.at(0).toObject();
            if (how == 0)
                list.remove(QStringLiteral("songCount"));
            else if (how == 1)
                list.insert(QStringLiteral("songCount"), QJsonValue::Null);
            else if (how == 2)
                list.insert(QStringLiteral("songCount"), QStringLiteral("3"));
            all[0] = list;
            if (how == 3)
                all.removeFirst();
            lists.insert(QStringLiteral("playlist"), all);
            body->insert(QStringLiteral("playlists"), lists);
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(mix(r).songIds, with);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).first().songIds, his);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
    }

    void aWriteBetweenTheTwoLooksIsSeen()
    {
        // The write that added s0 was given up; he has taken s0 out again. It lands once getPlaylists is answered, and s0's
        // file is missing: getPlaylist shows the list he asks for, and the count is of the list before. Both are asked again.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool given = false, landed = false;
        r.fake.pre = [&](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("createPlaylist") && !given ? (given = true, -1) : 0; };
        const QStringList with { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") };
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), with));
        QTRY_VERIFY(given);
        QTest::qWait(60);
        r.fake.listed = [&] {
            if (landed)
                return;
            landed = true;
            r.fake.changeListElsewhere(s(u"pl1"), with);
            mix(r).hidden = { s(u"s0") };
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QVERIFY(landed);
        QCOMPARE(mix(r).songIds, with);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(),
            s(u"\"Mix\" has songs whose files Navidrome cannot find just now: your version is kept as \"%1\".").arg(Plays::keptListName(s(u"Mix"))));
    }

    void aListThatMovedTwiceIsNotCountedByAnOlderState()
    {
        // (round 2) As above, but the list moves at both looks: someone changes it after the first count; after the second the
        // write that added s0 lands, s0's file missing. The list shown is the one he asks for, and the count, 3 as well, is of the
        // state before. That says nothing of this one: his edit is not called taken.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool given = false;
        int looks = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("createPlaylist") && !given ? (given = true, -1) : 0; };
        const QStringList with { s(u"s1"), s(u"s2"), s(u"s3"), s(u"s0") };
        const QStringList his { s(u"s1"), s(u"s2"), s(u"s3") };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), with));
        QTRY_VERIFY(given);
        QTest::qWait(60);
        r.fake.listed = [&] {
            ++looks;
            if (looks == 1)
                r.fake.changeListElsewhere(s(u"pl1"), { s(u"s1"), s(u"s2"), s(u"s4") });
            if (looks == 2) {
                r.fake.changeListElsewhere(s(u"pl1"), with);
                mix(r).hidden = { s(u"s0") };
            }
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), his));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(looks, 2);
        QCOMPARE(mix(r).songIds, with);
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->keptLists(s(u"n1")).first().songIds, his);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
    }

    void anEditWithNothingMovedAsksEachOnce()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(asked(r, s(u"getPlaylists")), 1);
        QCOMPARE(asked(r, s(u"getPlaylist")), 1);
        QCOMPARE(asked(r, s(u"createPlaylist")), 1);
    }

    void aListThatMovesAtEveryLookIsAConflict()
    {
        // Someone goes on changing it: it is asked for twice, not for ever, and is a conflict.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.listed = [&r] { r.fake.changeListElsewhere(s(u"pl1"), { s(u"s4") }); };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2") }));
        QTRY_COMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), changedWords(s(u"Mix")));
        QCOMPARE(asked(r, s(u"getPlaylists")), 2);
        QCOMPARE(writes(r), 0);
    }

    void severalCopiesFoundLaterAreSaid()
    {
        // The first send was given up, and Navidrome made it twice (a gateway sent it again). The next look finds both.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (++sent == 1) {
                putList(r, s(u"one"), s(u"Copy"), { s(u"s3") });
                putList(r, s(u"two"), s(u"Copy"), { s(u"s3") });
            }
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(sent, 1);
        QCOMPARE(copies(r), 2);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().at(1).toString(), s(u"\"Copy\" was made on Navidrome. Another new list of that name is there too: look which one you want to keep."));
    }

    void hisOwnListOfThatNameIsNoCopy_data()
    {
        QTest::addColumn<bool>("made");
        QTest::addColumn<QStringList>("songs");
        QTest::newRow("the copy was made too") << true << QStringList { s(u"s1"), s(u"s2") };
        QTest::newRow("the copy was not made") << false << QStringList { s(u"s1"), s(u"s2") };
        QTest::newRow("the copy was not made, his has as many songs") << false << QStringList { s(u"s1") };
        QTest::newRow("(round 2) the copy was not made, his holds every song sent") << false << QStringList { s(u"s3"), s(u"s1"), s(u"s2") };
    }
    void hisOwnListOfThatNameIsNoCopy()
    {
        // While the first send was given up he makes a list of that name himself, on Navidrome's page. It is not taken for the
        // copy, and not counted as one: with no copy there, the copy is made. (round 2) That there are two is said then; and a list
        // that holds every song sent is all he asked for: no other is made.
        QFETCH(bool, made);
        QFETCH(QStringList, songs);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"his"), s(u"Copy"), songs);
            if (made)
                putList(r, s(u"ours"), s(u"Copy"), { s(u"s3") });
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        const bool all = songs.contains(s(u"s3"));
        QCOMPARE(sent, made || all ? 1 : 2);
        QCOMPARE(copies(r), all ? 1 : 2);
        QCOMPARE(onServer(r, s(u"his"))->songIds, songs);
        QCOMPARE(said.size(), made || all ? 0 : 1);
    }

    void oneVersionIsKeptForOneEdit_data()
    {
        QTest::addColumn<bool>("all");
        QTest::addColumn<bool>("restart");
        for (const bool all : { false, true })
            for (const bool restart : { false, true })
                QTest::newRow(qPrintable(QStringLiteral("%1%2").arg(QLatin1String(all ? "every file is missing" : "one file is missing"), QLatin1String(restart ? ", after a restart" : "")))) << all << restart;
    }
    void oneVersionIsKeptForOneEdit()
    {
        // The write comes out short and its version is kept; the new name is taken and its answer lost. The list is as it
        // should be: no second version, a shorter or an empty one, and nothing said twice.
        QFETCH(bool, all);
        QFETCH(bool, restart);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        auto said = std::make_unique<QSignalSpy>(r.plays.get(), &Plays::listNotSent);
        const QStringList his { s(u"s1"), s(u"s4"), s(u"s2") };
        bool named = false;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("createPlaylist"))
                mix(r).hidden = all ? his : QStringList { s(u"s4") };
            return 0;
        };
        r.fake.post = [&](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("updatePlaylist") && !named ? (named = true, -1) : 0; };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"New"), his));
        QTRY_VERIFY(named);
        QCOMPARE(said->size(), 1);
        if (restart) {
            QTest::qWait(60); // in the wait
            r.make();
            said = std::make_unique<QSignalSpy>(r.plays.get(), &Plays::listNotSent);
            r.plays->setServers({ r.server() });
            r.plays->sendWaiting();
        }
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(said->size(), restart ? 0 : 1);
        QCOMPARE(mix(r).name, s(u"New"));
        QCOMPARE(mix(r).songIds, his);
        const QList<Plays::KeptList> kept = r.plays->keptLists(s(u"n1"));
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().songIds, his);
        QCOMPARE(asked(r, s(u"createPlaylist")), 1);
        QCOMPARE(nameOf(r, s(u"pl1")), s(u"New"));
    }

    void twoEditsKeepTwoVersions()
    {
        // The other side: a second edit of the same list that comes out short is an edit of its own.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        r.fake.songs.removeLast(); // s4
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s4") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s2"), s(u"s4") }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.plays->keptLists(s(u"n1")).size(), 2);
    }

    void anyOneLookThatFailsChangesNoList()
    {
        // RM-LOOK, for a list's songs: an edit waits, and one of its songs has a new id since. From the send on, the first question to
        // the file is refused, once; in the next round the second; and so on through all of them. Whichever it is: the list the owner
        // asked for is written, once, with the song by its new id, and nothing is kept or said.
        int looks = 0;
        for (int nth = 1; nth == 1 || looks >= nth - 1; ++nth) {
            const QByteArray at = "look " + QByteArray::number(nth);
            QVERIFY2(nth < 300, "the looks have no end");
            Rig r;
            QVERIFY(r.start());
            r.plays->setRetryMs(50);
            r.plays->setServers({});
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s1"), s(u"s2") }));
            FakeSubsonic::Song other = r.fake.songs.at(1); // the same recording's name on another album
            other.id = s(u"decoy");
            other.albumId = s(u"other");
            r.fake.songs[1].id = s(u"real");
            r.fake.songs.append(other);
            mix(r).songIds = { s(u"real"), s(u"s2"), s(u"s3") };
            QVERIFY(r.sync());
            QSignalSpy said(r.plays.get(), &Plays::listNotSent);
            looks = 0;
            refuse = [&looks, nth](int action, const QByteArray &, const QByteArray &) { return (action == kSelect || action == kPragma) && ++looks == nth; };
            r.plays->setServers({ r.server() });
            r.plays->catalogueSynced(s(u"n1"));
            const bool went = QTest::qWaitFor([&r] { return asked(r, s(u"createPlaylist")) > 0; }, 5000);
            QTest::qWait(30);
            refuse = nullptr;
            QVERIFY2(went, at.constData());
            QVERIFY2(QTest::qWaitFor([&r] { return r.plays->waiting(s(u"n1")).isEmpty(); }, 5000), at.constData());
            QVERIFY2(mix(r).songIds == (QStringList { s(u"real"), s(u"s2") }), (at + ": " + mix(r).songIds.join(u' ').toUtf8()).constData());
            QVERIFY2(asked(r, s(u"createPlaylist")) == 1, (at + ": written again").constData());
            QVERIFY2(said.isEmpty() && r.plays->keptLists(s(u"n1")).isEmpty(), (at + ": kept or said").constData());
        }
        QVERIFY2(looks > 5, qPrintable(QString::number(looks)));
        qInfo("%d looks", looks);
    }

    void aListThatIsNotEmptyAfterAllIsSaid_data()
    {
        QTest::addColumn<int>("added");
        QTest::newRow("a song put in while it was emptied") << 1;
        QTest::newRow("two songs") << 2;
        QTest::newRow("none") << 0;
    }
    void aListThatIsNotEmptyAfterAllIsSaid()
    {
        // The songs shown are taken out by their places; one put first meanwhile pushes the others back (Known: the moment
        // between the last look and the write). The read after it shows that the list is not empty.
        QFETCH(int, added);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        bool once = false;
        r.fake.checked = [&](const QString &id) {
            if (once || id != QLatin1String("pl1"))
                return;
            once = true;
            for (int i = 0; i < added; ++i)
                mix(r).songIds.prepend(s(u"s4"));
        };
        QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), {}));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(mix(r).songIds.size(), added);
        QTest::qWait(200);
        QCOMPARE(said.size(), added ? 1 : 0);
        if (added)
            QCOMPARE(said.first().at(1).toString(),
                added == 1 ? s(u"\"Mix\" was emptied on Navidrome, but songs were added to it meanwhile: it still has 1 song.")
                           : s(u"\"Mix\" was emptied on Navidrome, but songs were added to it meanwhile: it still has 2 songs."));
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    }
};

QTEST_GUILESS_MAIN(RemoteListsCountTest)
#include "tst_remote_lists_count.moc"
