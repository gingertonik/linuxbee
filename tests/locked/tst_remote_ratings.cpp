// LOCKED ACCEPTANCE TEST (N-7a: a remote song's rating and Love, set on the server). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-RATE) and design 14, section 5.2. The rig is tst_remote_plays': a
// catalogue synced from the fake, Plays with the test's clock, and a Player for the row on order.
#include <QDir>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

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

// The catalogue's view of a song, read on a connection of the test's own.
QString tagOf(Rig &r, const QString &id, const QString &field)
{
    Catalogue c;
    if (!c.open(r.db(), s(u"n1"), nullptr))
        return s(u"(no catalogue)");
    const std::optional<LibraryTrack> t = c.track(id);
    return t ? t->tags.first(field) : s(u"(no song)");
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

class RemoteRatingsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void whatCannotBeSetIsRefused();
    void fourIsSentAsFourAndShownAtOnce();
    void zeroClears();
    void loveIsSentAsStarAndUnstar();
    void banIsRefused();
    void aWaitingChangeWinsOverASync();
    void playsAndChangesGoInOneOrder();
    void aConfirmedChangeIsNotSentAgain();
};

void RemoteRatingsTest::whatCannotBeSetIsRefused()
{
    // RM-RATE: a half star, a value out of range, a local path, a song no catalogue holds: refused, nothing changed
    // or queued or sent.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QVERIFY(!r.plays->setRating(r.uri(s(u"s1")), 3.5));
    QVERIFY(!r.plays->setRating(r.uri(s(u"s1")), 6));
    QVERIFY(!r.plays->setRating(r.uri(s(u"s1")), -1));
    QVERIFY(!r.plays->setRating(s(u"/music/a.flac"), 4));
    QVERIFY(!r.plays->setRating(r.uri(s(u"s99")), 4));
    QVERIFY(!r.plays->setLoved(s(u"/music/a.flac"), true));
    QVERIFY(!r.plays->setLoved(r.uri(s(u"s99")), true));
    QTest::qWait(300);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(sentLog(r).isEmpty());
    QCOMPARE(tagOf(r, s(u"s1"), s(u"Rating")), QString());
}

void RemoteRatingsTest::fourIsSentAsFourAndShownAtOnce()
{
    // RM-RATE: 4 stars: the catalogue shows 4 at once, it waits while the server is not reached, and it is sent as
    // setRating 4, a POST with the key in its body; the server then holds 4.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 4));
    QCOMPARE(tagOf(r, s(u"s1"), s(u"Rating")), s(u"4"));
    QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(sentLog(r), QStringList { s(u"setRating s1 4") });
    for (const FakeSubsonic::Request &x : r.fake.requestsTo(s(u"setRating"))) {
        QCOMPARE(x.method, QByteArray("POST"));
        QVERIFY(!x.urlQuery.hasQueryItem(s(u"apiKey")));
    }
    QCOMPARE(r.fake.songs.at(1).userRating, 4);
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
}

void RemoteRatingsTest::zeroClears()
{
    // RM-RATE: 0 clears: the catalogue shows no rating, and setRating 0 is sent.
    Rig r;
    r.before = [](FakeSubsonic &f) { f.songs[2].userRating = 3; };
    QVERIFY(r.start());
    QCOMPARE(tagOf(r, s(u"s2"), s(u"Rating")), s(u"3"));
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 0));
    QCOMPARE(tagOf(r, s(u"s2"), s(u"Rating")), QString());
    QTRY_COMPARE(sentLog(r), QStringList { s(u"setRating s2 0") });
    QCOMPARE(r.fake.songs.at(2).userRating, 0);
}

void RemoteRatingsTest::loveIsSentAsStarAndUnstar()
{
    // RM-RATE: Love is the server's star: star, then unstar, in that order, each shown at once.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QVERIFY(r.plays->setLoved(r.uri(s(u"s3")), true));
    QCOMPARE(tagOf(r, s(u"s3"), s(u"Love")), s(u"L"));
    QTRY_COMPARE(sentLog(r), QStringList { s(u"star s3") });
    QVERIFY(r.fake.songs.at(3).starred);
    QVERIFY(r.plays->setLoved(r.uri(s(u"s3")), false));
    QCOMPARE(tagOf(r, s(u"s3"), s(u"Love")), QString());
    QTRY_COMPARE(sentLog(r), (QStringList { s(u"star s3"), s(u"unstar s3") }));
    QVERIFY(!r.fake.songs.at(3).starred);
}

void RemoteRatingsTest::banIsRefused()
{
    // RM-RATE: Ban has no server counterpart: refused, nothing queued or sent, Love untouched.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    QVERIFY(!r.plays->setBanned(r.uri(s(u"s1"))));
    QTest::qWait(300);
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(sentLog(r).isEmpty());
    QCOMPARE(tagOf(r, s(u"s1"), s(u"Love")), QString());
}

void RemoteRatingsTest::aWaitingChangeWinsOverASync()
{
    // RM-RATE: a change still waiting is the owner's latest act. A sync that says otherwise leaves the catalogue
    // showing it, and it is still sent; once nothing waits, the server's value at a sync replaces the catalogue's.
    Rig r;
    r.before = [](FakeSubsonic &f) { f.songs[1].userRating = 2; };
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 5));
    QVERIFY(r.plays->setLoved(r.uri(s(u"s4")), true));
    QVERIFY(r.sync()); // the server still says 2, and s4 not loved
    QCOMPARE(tagOf(r, s(u"s1"), s(u"Rating")), s(u"5"));
    QCOMPARE(tagOf(r, s(u"s4"), s(u"Love")), s(u"L"));
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(sentLog(r), (QStringList { s(u"setRating s1 5"), s(u"star s4") }));
    QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    r.fake.songs[1].userRating = 1; // changed on the server afterwards; nothing waits
    QVERIFY(r.sync());
    QCOMPARE(tagOf(r, s(u"s1"), s(u"Rating")), s(u"1"));
    QCOMPARE(tagOf(r, s(u"s4"), s(u"Love")), s(u"L"));
}

void RemoteRatingsTest::playsAndChangesGoInOneOrder()
{
    // RM-RATE, RM-PLAYS: one queue: a play, a rating, a play, a Love, made while the server is not reached, are
    // sent in the order they were made.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    countPlay(r, s(u"s1"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
    QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
    countPlay(r, s(u"s3"));
    QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 3);
    QVERIFY(r.plays->setLoved(r.uri(s(u"s4")), true));
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE(sentLog(r),
        (QStringList { s(u"scrobble s1"), s(u"setRating s2 4"), s(u"scrobble s3"), s(u"star s4") }));
}

void RemoteRatingsTest::aConfirmedChangeIsNotSentAgain()
{
    // RM-RATE, RM-PLAYS (round 4): the server confirms a rating whose row cannot be taken out (another writer holds
    // the file): it is sent once, and is not waiting. A change made while the file is held is refused whole.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({});
    QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 4));
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_VERIFY(!sentLog(r).isEmpty());
    QTest::qWait(500);
    QCOMPARE(sentLog(r), QStringList { s(u"setRating s1 4") });
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QVERIFY(!r.plays->setRating(r.uri(s(u"s2")), 5));
    hold.release();
    QCOMPARE(tagOf(r, s(u"s2"), s(u"Rating")), QString()); // (looked at only now: opening the catalogue writes)
    r.plays->sendWaiting();
    r.plays.reset();
    r.make(); // the next start finds nothing
    QVERIFY(r.plays->waiting(s(u"n1")).isEmpty());
    QCOMPARE(sentLog(r), QStringList { s(u"setRating s1 4") });
}

QTEST_GUILESS_MAIN(RemoteRatingsTest)
#include "tst_remote_ratings.moc"
