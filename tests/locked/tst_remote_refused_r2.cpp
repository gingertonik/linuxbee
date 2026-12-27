// LOCKED ACCEPTANCE TEST (N-7c round 2: a gateway is not Navidrome; the owner's last word by any clock; what is said is true).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-REFUSED, RM-LISTS, RM-PLAYS). Every request goes to the fake.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <functional>
#include <optional>

#include "library/library.h"
#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/plays.h"
#include "remote/reach.h"
#include "remote/remote.h"
#include "support/fakesubsonic.h"

#pragma GCC diagnostic ignored "-Wunused-function" // the rig is shared, and not all of it is used here
#pragma GCC diagnostic ignored "-Wunused-variable"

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
        if (before)
            before(fake);
        if (!sync())
            return false;
        make();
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

// Runs statements on a file through a connection of its own; the first error, or nothing.
QString runSql(const QString &path, const QStringList &statements)
{
    QString error;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"by-hand"));
        db.setDatabaseName(path);
        if (!db.open())
            error = s(u"not opened");
        for (const QString &sql : statements) {
            QSqlQuery q(db);
            if (error.isEmpty() && !q.exec(sql))
                error = sql + s(u": ") + q.lastError().text();
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"by-hand"));
    return error;
}

// Every row of a query, its values joined by "|".
QStringList look(const QString &path, const QString &sql)
{
    QStringList out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"look"));
        db.setDatabaseName(path);
        db.setConnectOptions(s(u"QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            QSqlQuery q(db);
            if (!q.exec(sql))
                out.append(s(u"error: ") + q.lastError().text());
            while (q.next()) {
                QStringList row;
                for (int i = 0; i < q.record().count(); ++i)
                    row.append(q.value(i).isNull() ? s(u"NULL") : q.value(i).toString());
                out.append(row.join(u'|'));
            }
            q.finish();
        } else {
            out.append(s(u"error: not opened"));
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"look"));
    return out;
}

// What the fake was sent, in order: "scrobble s1", "setRating s2 4", "star s3" ... (now-playings left out)
QStringList sentLog(const Rig &r)
{
    QStringList out;
    for (const FakeSubsonic::Request &x : r.fake.requests) {
        const QString id = x.query.queryItemValue(s(u"id"));
        if (x.endpoint == QLatin1String("scrobble") && x.query.queryItemValue(s(u"submission")) != QLatin1String("false"))
            out.append(s(u"scrobble ") + id);
        else if (x.endpoint == QLatin1String("setRating"))
            out.append(s(u"setRating ") + id + u' ' + x.query.queryItemValue(s(u"rating")));
        else if (x.endpoint == QLatin1String("star") || x.endpoint == QLatin1String("unstar"))
            out.append(x.endpoint + u' ' + id);
    }
    return out;
}

void countPlay(Rig &r, const QString &id)
{
    r.queue.playNow({ r.uri(id) }, 0);
    QTRY_COMPARE(r.player.currentPath(), r.uri(id));
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
}

}

namespace {

// (N-6 round 4) Another writer holds remote.db for as long as this lives.
struct Hold {
    QString name = QStringLiteral("refused-hold");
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

namespace {

const QString kOne = QStringLiteral("Navidrome did not take 1 play or rating: it is kept, and sent once more when linuxBee next starts");

// What the fake is to answer to the changes and plays of one song: an error's code, or minus an HTTP status, or -1 none.
std::function<int(const FakeSubsonic::Request &)> refuses(const QString &id, int answer)
{
    return [id, answer](const FakeSubsonic::Request &q) {
        const bool one = q.endpoint == QLatin1String("setRating") || q.endpoint == QLatin1String("star") || q.endpoint == QLatin1String("unstar")
            || (q.endpoint == QLatin1String("scrobble") && q.query.queryItemValue(QStringLiteral("submission")) != QLatin1String("false"));
        return one && q.query.queryItemValue(QStringLiteral("id")) == id ? answer : 0;
    };
}

void make(Rig &r, int kind, const QString &id) // 0 a play, 1 a rating, 2 Love
{
    if (kind == 0)
        countPlay(r, id);
    else
        QVERIFY(kind == 1 ? r.plays->setRating(r.uri(id), 5) : r.plays->setLoved(r.uri(id), true));
}

QString textOf(int kind, const QString &id)
{
    return kind == 0 ? s(u"scrobble ") + id : kind == 1 ? s(u"setRating ") + id + s(u" 5") : s(u"star ") + id;
}

QVariant onFile(const QString &path, const QString &sql)
{
    QVariant out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"refused-file"));
        db.setDatabaseName(path);
        QSqlQuery q(db);
        if (db.open() && q.exec(sql))
            out = q.next() ? q.value(0) : QVariant(true);
    }
    QSqlDatabase::removeDatabase(s(u"refused-file"));
    return out;
}

void go(Rig &r)
{
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
}

}

namespace {

constexpr qint64 kDay = 24 * 3600 * qint64(1000);

LibraryTrack local(const QString &album, const QString &track)
{
    LibraryTrack t;
    t.path = QStringLiteral("/music/") + album + u'-' + track + QStringLiteral(".flac");
    t.tags.fields.insert(QStringLiteral("Album"), { album });
    t.tags.fields.insert(QStringLiteral("Track#"), { track });
    return t;
}

void withAList(FakeSubsonic &fake)
{
    FakeSubsonic::Playlist mix;
    mix.id = QStringLiteral("pl1");
    mix.name = QStringLiteral("Mix");
    mix.songIds = { QStringLiteral("s1"), QStringLiteral("s2"), QStringLiteral("s3") };
    fake.playlists.append(mix);
}

int asked(const Rig &r, const QString &endpoint)
{
    return int(r.fake.requestsTo(endpoint).size());
}

Server named(const Rig &r, const QString &key)
{
    Server server = r.server();
    server.key = key;
    return server;
}

QString fileOf(const Rig &r, const QString &key)
{
    return r.remoteData() + u'/' + key + s(u"/remote.db");
}

// A sync of the server under another name, into that name's file.
bool syncAs(Rig &r, const QString &key)
{
    Catalogue catalogue;
    if (!QDir().mkpath(r.remoteData() + u'/' + key) || !catalogue.open(fileOf(r, key), key, nullptr))
        return false;
    Sync run(named(r, key), &catalogue);
    std::optional<SyncReport> report;
    QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &one) { report = one; });
    run.start();
    return QTest::qWaitFor([&report] { return report.has_value(); }, 30000) && report->completed;
}

// The server is there and answers nothing: what is done now waits in n1's queue, which knows its address, so it can be carried.
void waitsInN1(Rig &r)
{
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    r.plays->setServers({ r.server() });
}

const QString kCarried = QStringLiteral("SELECT donor FROM carried");
const QString kChanges = QStringLiteral("SELECT kind, value FROM pending WHERE kind <> 0 ORDER BY seq");

}

class RemoteRefusedRound2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aGatewaysAnswerSetsNothingAside_data()
    {
        QTest::addColumn<int>("answer");
        QTest::newRow("404: it does not know the server just now") << -404;
        QTest::newRow("400") << -400;
        QTest::newRow("503") << -503;
        QTest::newRow("a login page") << -200;
    }
    void aGatewaysAnswerSetsNothingAside()
    {
        // Navidrome is not there, and what stands before it gives this to everything, a ping too. For ten waits nothing is set aside or
        // said; when it is back, all go in the same run, in their order, once.
        QFETCH(int, answer);
        Rig r;
        QVERIFY(r.start());
        r.plays->setRetryMs(50);
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        countPlay(r, s(u"s3"));
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        r.fake.pre = [answer](const FakeSubsonic::Request &) { return answer; };
        go(r);
        QTRY_VERIFY_WITH_TIMEOUT(sentLog(r).size() >= 10, 15000);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), sentLog(r).size()); // nothing goes past it
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0);
        r.fake.pre = nullptr;
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(sentLog(r).last(3), (QStringList { s(u"scrobble s1"), s(u"setRating s2 4"), s(u"scrobble s3") }));
        QCOMPARE(sentLog(r).count(s(u"scrobble s3")), 1);
        for (const QList<QVariant> &each : std::as_const(said))
            QCOMPARE(each.at(1).toInt(), 0);
    }

    void norAnEditOfAList_data()
    {
        QTest::addColumn<int>("what"); // 0 an edit, 1 a delete, 2 a copy
        QTest::addColumn<int>("answer");
        const char *const what[] = { "an edit", "a delete", "a copy" };
        for (int i = 0; i < 3; ++i)
            for (const int answer : { -404, -503, -200 })
                QTest::newRow(qPrintable(QStringLiteral("%1, %2").arg(QLatin1String(what[i])).arg(-answer))) << i << answer;
    }
    void norAnEditOfAList()
    {
        // RM-LISTS: three such answers were "Navidrome did not take", and the edit was not sent again, not even at the next start.
        QFETCH(int, what);
        QFETCH(int, answer);
        Rig r;
        r.before = withAList;
        QVERIFY(r.start());
        r.plays->setRetryMs(50);
        r.plays->setServers({});
        QSignalSpy said(r.plays.get(), &Plays::listNotSent);
        if (what == 0)
            QVERIFY(r.plays->replacePlaylist(s(u"n1"), s(u"pl1"), s(u"Mix"), { s(u"s3"), s(u"s1") }));
        else if (what == 1)
            QVERIFY(r.plays->deletePlaylist(s(u"n1"), s(u"pl1")));
        else
            QVERIFY(r.plays->copyToServer(s(u"n1"), s(u"Copy"), { local(s(u"Album 0"), s(u"4")) }));
        const qsizetype mark = r.fake.requests.size();
        r.fake.pre = [answer](const FakeSubsonic::Request &) { return answer; };
        go(r);
        QTRY_VERIFY_WITH_TIMEOUT(r.fake.requests.size() >= mark + 16, 15000);
        QCOMPARE(said.size(), 0);
        QVERIFY(r.plays->keptLists(s(u"n1")).isEmpty());
        r.fake.pre = nullptr;
        if (what == 0)
            QTRY_COMPARE(r.fake.playlists.at(0).songIds, (QStringList { s(u"s3"), s(u"s1") }));
        else if (what == 1)
            QTRY_VERIFY(r.fake.playlists.isEmpty());
        else
            QTRY_COMPARE(r.fake.playlists.size(), 2);
        QTest::qWait(300);
        QCOMPARE(said.size(), 0);
        QCOMPARE(r.fake.playlists.size(), what == 0 ? 1 : what == 1 ? 0 : 2);
    }

    void aPlainErrorIsBelievedWhenNavidromeAnswers()
    {
        // The other side: one song's requests get a plain 404, and Navidrome itself is there. A ping follows each; the third sets the play
        // aside, and the rest go. Navidrome's own error needs no ping.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        countPlay(r, s(u"s2"));
        const int before = asked(r, s(u"ping"));
        r.fake.pre = refuses(s(u"s1"), -404);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QTRY_VERIFY(sentLog(r).contains(s(u"scrobble s2")));
        QCOMPARE(asked(r, s(u"ping")) - before, 3);
        r.fake.pre = refuses(s(u"s3"), 70);
        countPlay(r, s(u"s3"));
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 2);
        QCOMPARE(asked(r, s(u"ping")) - before, 3);
    }

    void aKeyRefusedAtThePing()
    {
        // The ping is refused for its key: RM-AUTH, nothing more is asked, and the play is not set aside.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.pre = [](const FakeSubsonic::Request &q) { return q.endpoint == QLatin1String("ping") ? 40 : q.endpoint == QLatin1String("scrobble") ? -404 : 0; };
        QSignalSpy heard(r.plays.get(), &Plays::heard);
        go(r);
        QTRY_VERIFY(!heard.isEmpty() && heard.last().at(2).toBool());
        QTest::qWait(700);
        QCOMPARE(sentLog(r).size(), 1);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0);
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    }

    void aCarryOfAnEarlierRunIsLookedOver_data()
    {
        QTest::addColumn<bool>("closed");
        QTest::newRow("the sync comes in the same run") << false;
        QTest::newRow("linuxBee is closed before it") << true;
    }
    void aCarryOfAnEarlierRunIsLookedOver()
    {
        // Two old names of a server hold a rating of one song, under two ids, and come into a new name's queue with the older one last. There
        // is no catalogue there yet, so it cannot be told that they are one song. The first sync tells it: the older is not sent.
        QFETCH(bool, closed);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({ r.server() });
        r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 2));
        r.plays->setServers({});
        QVERIFY(QDir().mkpath(r.remoteData() + s(u"/n3")));
        QVERIFY(QFile::copy(r.db(), fileOf(r, s(u"n3")))); // the older one, as s1
        QCOMPARE(runSql(r.db(), { s(u"UPDATE pending SET songId = 'new1', value = 5, timeMs = timeMs + 60000") }), QString());
        const Server again = named(r, s(u"n4"));
        r.plays->setServers({ again });
        QCOMPARE(look(fileOf(r, s(u"n4")), kChanges), (QStringList { s(u"1|5"), s(u"1|2") }));
        r.fake.pre = nullptr;
        r.fake.songs[1].id = s(u"new1");
        if (closed) {
            r.plays->setServers({});
            r.make();
        }
        QVERIFY(syncAs(r, s(u"n4")));
        const qsizetype mark = sentLog(r).size();
        r.plays->setServers({ again });
        r.plays->catalogueSynced(s(u"n4"));
        QTRY_VERIFY(r.plays->waiting(s(u"n4")).isEmpty());
        QCOMPARE(sentLog(r).mid(mark), QStringList { s(u"setRating new1 5") });
        QCOMPARE(r.fake.songs.at(1).userRating, 5);
    }

    void aClockSetBackMakesNoOlderChangeTheLater_data()
    {
        QTest::addColumn<bool>("love");
        QTest::newRow("a rating") << false;
        QTest::newRow("a Love") << true;
    }
    void aClockSetBackMakesNoOlderChangeTheLater()
    {
        // Rated 2, the clock an hour back, rated 5; then the queue is carried, which goes by the times. His last word is 5.
        QFETCH(bool, love);
        Rig r;
        QVERIFY(r.start());
        waitsInN1(r);
        const auto change = [&](bool last) { return love ? r.plays->setLoved(r.uri(s(u"s1")), !last) : r.plays->setRating(r.uri(s(u"s1")), last ? 5 : 2); };
        QVERIFY(change(false));
        r.nowMs -= 3600 * 1000;
        QVERIFY(change(true));
        r.plays->setServers({});
        r.plays->setServers({ named(r, s(u"n4")) });
        QCOMPARE(look(fileOf(r, s(u"n4")), kCarried), QStringList { s(u"n1") });
        QCOMPARE(look(fileOf(r, s(u"n4")), kChanges), QStringList { love ? s(u"2|0") : s(u"1|5") });
    }

    void norInAQueueThatWasCarriedIntoOnce()
    {
        // The record of a carry stays in the file, so each later run looks over the ratings by their times.
        Rig r;
        QVERIFY(r.start());
        waitsInN1(r);
        countPlay(r, s(u"s2"));
        r.plays->setServers({});
        const Server again = named(r, s(u"n4"));
        r.plays->setServers({ again });
        QCOMPARE(look(fileOf(r, s(u"n4")), kCarried), QStringList { s(u"n1") });
        r.fake.pre = nullptr;
        QVERIFY(syncAs(r, s(u"n4")));
        r.plays->setServers({});
        const QString uri = songUri(s(u"n4"), s(u"s1"));
        QVERIFY(r.plays->setRating(uri, 2));
        r.nowMs -= 3600 * 1000;
        QVERIFY(r.plays->setRating(uri, 5));
        r.make();
        r.plays->setServers({ again });
        r.plays->catalogueSynced(s(u"n4"));
        QTRY_COMPARE(look(fileOf(r, s(u"n4")), kChanges), QStringList());
        QCOMPARE(sentLog(r).last(), s(u"setRating s1 5"));
        QCOMPARE(r.fake.songs.at(1).userRating, 5);
    }

    void theKeysAreIndexedBeforeTheyAreLookedBy()
    {
        // A thousand ratings with new ids held the window for 1.7 s: each was looked for in the whole catalogue. The indexes are there once
        // the queue has been looked over, before anything is sent.
        Rig r;
        QVERIFY(r.start());
        QVERIFY(QDir().mkpath(r.remoteData() + s(u"/n4")));
        QVERIFY(QFile::copy(r.db(), fileOf(r, s(u"n4")))); // a catalogue with songs, and nothing waits
        const QString indexes = s(u"SELECT count(*) FROM sqlite_master WHERE type = 'index' AND name LIKE 'songs_rematch%'");
        QCOMPARE(runSql(fileOf(r, s(u"n4")), { s(u"DROP INDEX IF EXISTS songs_rematch_album"), s(u"DROP INDEX IF EXISTS songs_rematch_title"), s(u"DROP INDEX IF EXISTS songs_rematch_mbid") }), QString());
        QCOMPARE(look(fileOf(r, s(u"n4")), indexes), QStringList { s(u"0") });
        waitsInN1(r);
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 5));
        r.plays->setServers({});
        r.plays->setServers({ named(r, s(u"n4")) });
        QCOMPARE(look(fileOf(r, s(u"n4")), kChanges), QStringList { s(u"1|5") });
        QCOMPARE(look(fileOf(r, s(u"n4")), indexes), QStringList { s(u"3") });
    }

    void onceADayItIsTriedAgain()
    {
        // linuxBee stays open for weeks. The play that was refused has one more try a day, with no sync and no restart; refused, it is set aside
        // again at once. What it is sent with is unchanged.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        const qint64 time = r.plays->waiting(s(u"n1")).first().timeMs;
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QCOMPARE(sentLog(r).size(), 3);
        r.nowMs += kDay / 2;
        r.plays->sendWaiting();
        QTest::qWait(300);
        QCOMPARE(sentLog(r).size(), 3);
        r.nowMs += kDay / 2;
        for (int i = 0; i < 3; ++i) {
            r.plays->sendWaiting();
            QTest::qWait(250);
        }
        QCOMPARE(sentLog(r).size(), 4);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
        r.fake.pre = nullptr;
        r.nowMs += kDay;
        countPlay(r, s(u"s2")); // a play he hears is enough
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(sentLog(r).size(), 6);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 5);
        QVERIFY(r.scrobbles().contains(std::make_pair(s(u"s1"), time)));
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0);
    }

    void aPlayInMemoryIsNotSaidToBeKept()
    {
        // The file is held, and the server refuses the play: it is in memory only, and lost if linuxBee closes. notWritten says so; notTaken,
        // whose words are "it is kept", counts it once the file has it.
        Rig r;
        QVERIFY(r.start());
        go(r);
        r.fake.pre = refuses(s(u"s1"), 70);
        QSignalSpy taken(r.plays.get(), &Plays::notTaken), written(r.plays.get(), &Plays::notWritten);
        {
            Hold hold(r.db());
            QVERIFY(hold.ok);
            countPlay(r, s(u"s1"));
            QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
            r.plays->catalogueSynced(s(u"n1"));
            QTest::qWait(300);
            for (const QList<QVariant> &each : std::as_const(taken))
                QCOMPARE(each.at(1).toInt(), 0);
            QCOMPARE(written.last().at(1).toInt(), 1);
        }
        r.plays->sendWaiting();
        QTRY_COMPARE(written.last().at(1).toInt(), 0);
        QVERIFY(!taken.isEmpty());
        QCOMPARE(taken.last().at(1).toInt(), 1);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QCOMPARE(sentLog(r).size(), 3);
    }

    void theBarSaysAllOfIt()
    {
        // One line for the three, what may be lost first: none covers another. Empty when there is nothing to say.
        QCOMPARE(Plays::statusWords(0, 0, 0), QString());
        QCOMPARE(Plays::statusWords(2, 0, 0), Plays::notWrittenWords(2));
        QCOMPARE(Plays::statusWords(0, 1, 0), Plays::notTakenWords(1));
        QCOMPARE(Plays::statusWords(0, 0, 3), Plays::notSentWords(3));
        QCOMPARE(Plays::statusWords(0, 1, 3), Plays::notTakenWords(1) + s(u". ") + Plays::notSentWords(3));
        QCOMPARE(Plays::statusWords(1, 2, 3), Plays::notWrittenWords(1) + s(u". ") + Plays::notTakenWords(2) + s(u". ") + Plays::notSentWords(3));
        QCOMPARE(Plays::notTakenWords(1), s(u"Navidrome did not take 1 play or rating: it is kept, and tried again later"));
        QCOMPARE(Plays::notTakenWords(2), s(u"Navidrome did not take 2 plays or ratings: they are kept, and tried again later"));
    }
};

QTEST_GUILESS_MAIN(RemoteRefusedRound2Test)
#include "tst_remote_refused_r2.moc"
