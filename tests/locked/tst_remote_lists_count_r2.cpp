// LOCKED ACCEPTANCE TEST (LISTS-COUNT round 2: which new list is the copy, and two lists are never left unsaid). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-LISTS). Every request goes to the fake.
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

namespace {

const QString kTwice = QStringLiteral("\"Copy\" was made 2 times on Navidrome: the first answer came too late. Delete the ones you do not want.");
const QString kBeside = QStringLiteral("\"Copy\" was made on Navidrome. Another new list of that name is there too: look which one you want to keep.");
const QString kWithoutOne = QStringLiteral("\"Copy\" was made on Navidrome without 1 song that is no longer there.");

QStringList wordsOf(const QSignalSpy &said)
{
    QStringList out;
    for (const QList<QVariant> &each : said)
        out.append(each.at(1).toString());
    return out;
}

}

class RemoteListsCountRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void twoCopiesAreSaidThoughALookFails_data()
    {
        QTest::addColumn<int>("look"); // what getPlaylist of the other list gives
        QTest::addColumn<QString>("words");
        QTest::newRow("it answers") << 0 << kTwice;
        QTest::newRow("500") << -500 << kBeside;
        QTest::newRow("504") << -504 << kBeside;
        QTest::newRow("404") << -404 << kBeside;
        QTest::newRow("cut") << -1 << kBeside;
        QTest::newRow("an error of Navidrome's") << 10 << kBeside;
        QTest::newRow("the key is refused") << 44 << kBeside;
        QTest::newRow("gone, though getPlaylists names it") << 70 << kBeside;
    }
    void twoCopiesAreSaidThoughALookFails()
    {
        // The copy was sent again, and the first one was made after the last look for it. Two stand, and that is said, whether or not
        // the one look at the other list is answered.
        QFETCH(int, look);
        QFETCH(QString, words);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("getPlaylist") && q.query.queryItemValue(s(u"id")) == QLatin1String("late"))
                return look;
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (++sent == 1)
                return -504;
            putList(r, s(u"late"), s(u"Copy"), { s(u"s3") });
            return 0;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_VERIFY_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).isEmpty(), 15000);
        QTRY_VERIFY(!said.isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 2);
        QCOMPARE(copies(r), 2);
        QCOMPARE(wordsOf(said), QStringList { words });
    }

    void hisCopyWithMoreInItIsStillTheCopy_data()
    {
        QTest::addColumn<QStringList>("now");
        QTest::newRow("a song added") << QStringList { s(u"s3"), s(u"s4"), s(u"s1") };
        QTest::newRow("a song put first") << QStringList { s(u"s1"), s(u"s3"), s(u"s4") };
        QTest::newRow("in another order") << QStringList { s(u"s4"), s(u"s3") };
        QTest::newRow("in another order, with one between") << QStringList { s(u"s4"), s(u"s1"), s(u"s3") };
    }
    void hisCopyWithMoreInItIsStillTheCopy()
    {
        // The copy was made and its answer lost; before the next look the owner changes it on his phone. Every song sent is in it: it is
        // the copy, no second one is made, and there is nothing to say.
        QFETCH(QStringList, now);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"ours"), s(u"Copy"), now);
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4), track(5) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 1);
        QCOMPARE(copies(r), 1);
        QCOMPARE(onServer(r, s(u"ours"))->songIds, now);
        QCOMPARE(wordsOf(said), QStringList());
    }

    void aCopyMadeAgainBesideAnotherListIsSaid_data()
    {
        QTest::addColumn<QStringList>("other");
        QTest::addColumn<bool>("lostAgain"); // the answer to the second send, too
        for (const bool lost : { false, true }) {
            const char *const more = lost ? ", and the second answer is lost" : "";
            QTest::newRow(qPrintable(QStringLiteral("one song taken out, another put in%1").arg(QLatin1String(more)))) << QStringList { s(u"s3"), s(u"s1") } << lost;
            QTest::newRow(qPrintable(QStringLiteral("other songs, as many%1").arg(QLatin1String(more)))) << QStringList { s(u"s1"), s(u"s2") } << lost;
            QTest::newRow(qPrintable(QStringLiteral("emptied%1").arg(QLatin1String(more)))) << QStringList() << lost;
        }
    }
    void aCopyMadeAgainBesideAnotherListIsSaid()
    {
        // A new list of the copy's name that lacks one of its songs may be the copy, changed, or the owner's own. That cannot be told: the
        // copy is made again, that list is left as it is, and he is told that there are two.
        QFETCH(QStringList, other);
        QFETCH(bool, lostAgain);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"other"), s(u"Copy"), other);
            return -504;
        };
        r.fake.post = [&](const FakeSubsonic::Request &q) { return lostAgain && q.endpoint == QLatin1String("createPlaylist") ? -1 : 0; };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4), track(5) }));
        QTRY_VERIFY_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).isEmpty(), 15000);
        QTest::qWait(200);
        QCOMPARE(sent, 2);
        QCOMPARE(copies(r), 2);
        QCOMPARE(onServer(r, s(u"other"))->songIds, other);
        QCOMPARE(r.fake.playlists.last().songIds, (QStringList { s(u"s3"), s(u"s4") }));
        QCOMPARE(wordsOf(said), QStringList { kBeside });
    }

    void aListWithSomeOfItsSongsIsAShortCopy()
    {
        // The other side: only songs of the copy, in their order, and not all. So it looks when Navidrome no longer has one of them. It is
        // taken for the copy and said to be short; no second one is made.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"ours"), s(u"Copy"), { s(u"s4") });
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4), track(5) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 1);
        QCOMPARE(wordsOf(said), QStringList { kWithoutOne });
    }

    void withEverySongGoneNoThirdEmptyListIsMade_data()
    {
        QTest::addColumn<bool>("always");
        QTest::newRow("the first answer is lost") << false;
        QTest::newRow("every answer is lost") << true;
    }
    void withEverySongGoneNoThirdEmptyListIsMade()
    {
        // The one song has left the server since the last sync, so the copy comes out empty. One empty list may be the owner's; two are
        // ours. Never a third; both things are said.
        QFETCH(bool, always);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.songs.removeLast(); // s4
        int sent = 0;
        r.fake.post = [&](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("createPlaylist") && (++sent == 1 || always) ? -1 : 0; };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(5) }));
        QTRY_VERIFY_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).isEmpty(), 15000);
        QTest::qWait(600);
        QCOMPARE(sent, 2);
        QCOMPARE(copies(r), 2);
        QStringList words = wordsOf(said);
        words.sort();
        QStringList expected { kTwice, kWithoutOne };
        expected.sort();
        QCOMPARE(words, expected);
    }

    void aListThatIsNeverAnsweredHoldsNothingBack_data()
    {
        QTest::addColumn<int>("look");
        QTest::newRow("500") << -500;
        QTest::newRow("cut") << -1;
        QTest::newRow("404") << -404;
        QTest::newRow("an error of Navidrome's") << 10;
    }
    void aListThatIsNeverAnsweredHoldsNothingBack()
    {
        // The new list of that name cannot be looked at, ever. After three tries it is one that cannot be told: the copy is made, he is
        // told that there are two, and the rating behind it goes. It is not said that Navidrome did not take the copy.
        QFETCH(int, look);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0, looks = 0, looksBefore = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("getPlaylist") && q.query.queryItemValue(s(u"id")) == QLatin1String("his")) {
                ++looks;
                return look;
            }
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (++sent > 1) {
                looksBefore = looks;
                return 0;
            }
            putList(r, s(u"his"), s(u"Copy"), { s(u"s1") });
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        QTRY_COMPARE_WITH_TIMEOUT(asked(r, s(u"setRating")), 1, 15000);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 2);
        QVERIFY2(looksBefore >= 3, qPrintable(QString::number(looksBefore)));
        QCOMPARE(copies(r), 2);
        QCOMPARE(wordsOf(said), QStringList { kBeside });
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
    }

    void aLookThatFailsOnceIsMadeAgain()
    {
        // The copy is there, and the first look at it fails: no second one is made.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0, looks = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("getPlaylist"))
                return ++looks == 1 ? 10 : 0;
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"ours"), s(u"Copy"), { s(u"s3") });
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 1);
        QCOMPARE(looks, 2);
        QCOMPARE(wordsOf(said), QStringList());
    }

    void aRestartBetweenTwoSendsForgetsNoCopy_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("the copy was made, another list is beside it") << 0;
        QTest::newRow("not made: sent again, and both come") << 1;
        QTest::newRow("made, and nothing beside it") << 2;
    }
    void aRestartBetweenTwoSendsForgetsNoCopy()
    {
        // (HELD-PLAYS) The answer to the first send is lost, and linuxBee is closed and started. It does not know then how often the copy
        // was sent: what is there is found, no third is made, and two lists of the name are never left unsaid.
        QFETCH(int, how);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist"))
                return 0;
            if (++sent == 1) {
                if (how != 1)
                    putList(r, s(u"ours"), s(u"Copy"), { s(u"s3") });
                if (how == 0)
                    putList(r, s(u"his"), s(u"Copy"), { s(u"s1") });
            } else {
                putList(r, s(u"first"), s(u"Copy"), { s(u"s3") });
                putList(r, s(u"second"), s(u"Copy"), { s(u"s3") });
            }
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_COMPARE(sent, 1);
        QTest::qWait(60); // in the wait
        r.make();
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_VERIFY_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).isEmpty(), 15000);
        QTest::qWait(500);
        QCOMPARE(sent, how == 1 ? 2 : 1);
        QCOMPARE(copies(r), how == 2 ? 1 : 2);
        QCOMPARE(wordsOf(said), how == 0 ? QStringList { kBeside } : how == 1 ? QStringList { kTwice } : QStringList());
    }

    void anEmptyListOfHisIsNotTheCopyAfterOneSend()
    {
        // (HELD-PLAYS) Every song has left the server, and there are two new empty lists after one send: one of them is the owner's, and
        // whether the other is the copy cannot be told. It is sent once more, not given up, and that there are several is said.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        r.fake.songs.removeLast(); // s4
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("createPlaylist") && ++sent == 1)
                putList(r, s(u"his"), s(u"Copy"), {});
            return 0;
        };
        r.fake.post = [&](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("createPlaylist") && sent == 1 ? -1 : 0; };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(5) }));
        QTRY_VERIFY_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).isEmpty(), 15000);
        QTest::qWait(500);
        QCOMPARE(sent, 2);
        QCOMPARE(copies(r), 3);
        QCOMPARE(said.size(), 2); // that there are several, and that the copy lacks its song
    }

    void afterOneSendTheOtherMayBeHis_data()
    {
        QTest::addColumn<QStringList>("his");
        QTest::newRow("the same songs") << QStringList { s(u"s3"), s(u"s4") };
        QTest::newRow("more songs") << QStringList { s(u"s4"), s(u"s1"), s(u"s3") };
        QTest::newRow("some of them") << QStringList { s(u"s3") };
    }
    void afterOneSendTheOtherMayBeHis()
    {
        // (HELD-PLAYS) The copy was sent once and its answer lost; the owner made a list of that name with its songs. It is not said that
        // the copy was made twice, for it was not: only that there is another list of that name.
        QFETCH(QStringList, his);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"ours"), s(u"Copy"), { s(u"s3"), s(u"s4") });
            putList(r, s(u"his"), s(u"Copy"), his);
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4), track(5) }));
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 1);
        QCOMPARE(copies(r), 2);
        QCOMPARE(wordsOf(said), QStringList { kBeside });
    }

    void aKeyRefusedInTheMiddleOfTheLooks()
    {
        // RM-AUTH: the row stays, nothing more is asked; with a new key it goes on, and the copy that is there is found.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        int sent = 0, looks = 0;
        r.fake.pre = [&](const FakeSubsonic::Request &q) {
            if (q.endpoint == QLatin1String("getPlaylist"))
                return ++looks == 1 ? 44 : 0;
            if (q.endpoint != QLatin1String("createPlaylist") || ++sent > 1)
                return 0;
            putList(r, s(u"ours"), s(u"Copy"), { s(u"s3") });
            return -504;
        };
        QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { track(4) }));
        QTRY_COMPARE(looks, 1);
        QTest::qWait(100);
        const qsizetype asked = r.fake.requests.size();
        QTest::qWait(700);
        QCOMPARE(r.fake.requests.size(), asked);
        QCOMPARE(sent, 1);
        r.fake.key = s(u"another-fake-key");
        r.plays->setServers({ r.server() });
        r.plays->sendWaiting();
        QTRY_COMPARE(looks, 2);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QTest::qWait(200);
        QCOMPARE(sent, 1);
        QCOMPARE(copies(r), 1);
        QCOMPARE(wordsOf(said), QStringList());
    }
};

QTEST_GUILESS_MAIN(RemoteListsCountRound2Test)
#include "tst_remote_lists_count_r2.moc"
