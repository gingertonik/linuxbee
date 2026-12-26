// LOCKED ACCEPTANCE TEST (N-7c: a play or a rating the server does not take). Written by the planner, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is reported,
// with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-REFUSED, RM-PLAYS, RM-RATE, RM-REACH). Every request goes to the fake.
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

#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/plays.h"
#include "remote/reach.h"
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

class RemoteRefusedTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void theWords()
    {
        QCOMPARE(Plays::notTakenWords(0), QString());
        QCOMPARE(Plays::notTakenWords(1), kOne);
        QCOMPARE(Plays::notTakenWords(3), s(u"Navidrome did not take 3 plays or ratings: they are kept, and sent once more when linuxBee next starts"));
    }

    void aRefusedOneIsKeptAndTheRestGo_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("answer");
        const char *kinds[] = { "a play", "a rating", "Love" };
        for (int kind = 0; kind < 3; ++kind)
            for (const int answer : { 70, 50, -400, -404, -413 })
                QTest::newRow(qPrintable(QStringLiteral("%1, %2").arg(QLatin1String(kinds[kind])).arg(answer))) << kind << answer;
    }
    void aRefusedOneIsKeptAndTheRestGo()
    {
        QFETCH(int, kind);
        QFETCH(int, answer);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        make(r, kind, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        countPlay(r, s(u"s3"));
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        QSignalSpy gone(r.plays.get(), &Plays::notSent);
        r.fake.pre = refuses(s(u"s1"), answer);
        go(r);
        const QString one = textOf(kind, s(u"s1"));
        const QStringList all { one, one, one, s(u"setRating s2 4"), s(u"scrobble s3") };
        QTRY_COMPARE(sentLog(r), all);
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        QVERIFY(r.plays->waiting(s(u"n1")).first().kept);
        QCOMPARE(r.plays->waiting(s(u"n1")).first().songId, s(u"s1"));
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QCOMPARE(r.plays->keptCount(s(u"n1")), 0);
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first(), (QVariantList { s(u"n1"), 1 }));
        QCOMPARE(gone.size(), 0);
        // not again in this run, whatever comes; said again after a sync
        r.plays->sendWaiting();
        r.plays->catalogueSynced(s(u"n1"));
        QTest::qWait(700);
        QCOMPARE(sentLog(r), all);
        QCOMPARE(said.size(), 2);
        QCOMPARE(said.last(), (QVariantList { s(u"n1"), 1 }));
    }

    void whatIsNoRefusalWaits_data()
    {
        QTest::addColumn<int>("answer");
        for (const int answer : { -1, -200, -401, -403, -408, -429, -500, -502, -504 })
            QTest::newRow(qPrintable(QString::number(answer))) << answer;
    }
    void whatIsNoRefusalWaits()
    {
        QFETCH(int, answer);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        r.fake.pre = refuses(s(u"s1"), answer);
        go(r);
        QTRY_VERIFY(sentLog(r).size() >= 5);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), sentLog(r).size()); // nothing goes past it
        QCOMPARE(said.size(), 0);
        QVERIFY(!r.plays->waiting(s(u"n1")).first().kept);
        r.fake.pre = nullptr;
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(sentLog(r).last(), s(u"setRating s2 4"));
    }

    void itIsSentOnceMoreInTheNextRun()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        const qint64 time = r.plays->waiting(s(u"n1")).first().timeMs;
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QCOMPARE(sentLog(r).size(), 3);
        for (int run = 1; run <= 2; ++run) { // refused again: kept again, at once
            r.make();
            QSignalSpy said(r.plays.get(), &Plays::notTaken);
            go(r);
            QTRY_COMPARE(sentLog(r).size(), 3 + run);
            QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
            r.plays->catalogueSynced(s(u"n1"));
            r.plays->sendWaiting();
            QTest::qWait(500);
            QCOMPARE(sentLog(r).size(), 3 + run);
            QVERIFY(said.size() >= 1);
        }
        r.fake.pre = nullptr;
        r.make();
        go(r);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(r.scrobbles().last(), std::make_pair(s(u"s1"), time)); // unchanged
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0);
    }

    void theRefusalsAreCountedOverRestarts()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.pre = refuses(s(u"s1"), 70);
        for (int run = 1; run <= 3; ++run) {
            r.make();
            r.plays->setRetryMs(600000); // one try a run
            go(r);
            QTRY_COMPARE(sentLog(r).size(), run);
            QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), run == 3 ? 1 : 0);
            QTest::qWait(100);
        }
    }

    void aNewerChangeWins_data()
    {
        QTest::addColumn<bool>("behind");
        QTest::addColumn<bool>("loved");
        QTest::addColumn<bool>("newId");
        QTest::newRow("rated again after the refusal") << false << false << false;
        QTest::newRow("rated again while it waited") << true << false << false;
        QTest::newRow("Loved, then not") << false << true << false;
        QTest::newRow("rated again under a new id") << false << false << true;
    }
    void aNewerChangeWins()
    {
        // The older value never reaches the server after the newer: not now, not in the next run.
        QFETCH(bool, behind);
        QFETCH(bool, loved);
        QFETCH(bool, newId);
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        const QString older = loved ? s(u"star s1") : s(u"setRating s1 5");
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        const auto rate = [&](bool first) { return loved ? r.plays->setLoved(r.uri(s(u"s1")), first) : r.plays->setRating(r.uri(s(newId && !first ? u"new1" : u"s1")), first ? 5 : 2); };
        QVERIFY(rate(true));
        QVERIFY(r.plays->setRating(r.uri(s(u"s3")), 1)); // another song's, refused too: it stays
        if (behind)
            QVERIFY(rate(false));
        r.fake.pre = [loved](const FakeSubsonic::Request &q) {
            const QString stars = q.query.queryItemValue(s(u"rating"));
            return (loved && q.endpoint == QLatin1String("star")) || (q.endpoint == QLatin1String("setRating") && (stars == QLatin1String("5") || stars == QLatin1String("1"))) ? 70 : 0;
        };
        go(r);
        if (!behind) {
            QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 2);
            if (newId) {
                r.fake.songs[1].id = s(u"new1");
                QVERIFY(r.sync());
                r.plays->catalogueSynced(s(u"n1"));
            }
            QVERIFY(rate(false));
        }
        const QString newer = loved ? s(u"unstar s1") : newId ? s(u"setRating new1 2") : s(u"setRating s1 2");
        QTRY_VERIFY(sentLog(r).contains(newer));
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        QCOMPARE(r.plays->waiting(s(u"n1")).first().songId, s(u"s3"));
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QCOMPARE(said.last(), (QVariantList { s(u"n1"), 1 }));
        QCOMPARE(sentLog(r).count(older), 3);
        r.fake.pre = nullptr;
        r.make();
        go(r);
        QTRY_VERIFY(r.plays->waiting(s(u"n1")).isEmpty());
        QCOMPARE(sentLog(r).count(older), 3);
        QCOMPARE(sentLog(r).last(), s(u"setRating s3 1"));
    }

    void aSyncShowsTheServersValue()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        QVERIFY(r.plays->setRating(r.uri(s(u"s1")), 5));
        const QString look = s(u"SELECT rating FROM songs WHERE id = 's1'");
        QCOMPARE(onFile(r.db(), look).toInt(), 5);
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        r.fake.songs[1].userRating = 3;
        QVERIFY(r.sync());
        QCOMPARE(onFile(r.db(), look).toInt(), 3);
    }

    void aHeldFileLosesNothing()
    {
        // The three refusals come while the file cannot be written: the rest goes, and the row is not sent a fourth time.
        // Freed, it is marked in the file, so the next run sends it once.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        r.fake.pre = refuses(s(u"s1"), 70);
        {
            Hold hold(r.db());
            QVERIFY(hold.ok);
            go(r);
            QTRY_COMPARE(sentLog(r).size(), 4);
            QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
            r.plays->sendWaiting();
            QTest::qWait(500);
            QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 3);
        }
        r.plays->sendWaiting();
        QTest::qWait(400);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 3);
        QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        r.make();
        go(r);
        QTRY_COMPARE(sentLog(r).count(s(u"scrobble s1")), 4);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QTest::qWait(500);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 4);
    }

    void aPlayInMemoryIsKeptToo()
    {
        Rig r;
        QVERIFY(r.start());
        go(r);
        r.fake.pre = refuses(s(u"s1"), 70);
        {
            Hold hold(r.db());
            QVERIFY(hold.ok);
            countPlay(r, s(u"s1"));
            QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
            countPlay(r, s(u"s2")); // behind it, in memory too
            QTRY_VERIFY(sentLog(r).contains(s(u"scrobble s2")));
            QTest::qWait(500);
            QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 3);
        }
        r.plays->sendWaiting();
        QTRY_COMPARE(r.plays->waiting(s(u"n1")).size(), 1);
        QVERIFY(r.plays->waiting(s(u"n1")).first().kept);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QTest::qWait(400);
        QCOMPARE(sentLog(r).count(s(u"scrobble s1")), 3);
        QCOMPARE(sentLog(r).count(s(u"scrobble s2")), 1);
    }

    void aQuestionThatIsRefusedHoldsNothingBack_data()
    {
        QTest::addColumn<int>("answer");
        QTest::newRow("an error of Navidrome's") << 10;
        QTest::newRow("a plain 400") << -400;
    }
    void aQuestionThatIsRefusedHoldsNothingBack()
    {
        // The catalogue has no song, so the server is asked for each play's id first (RM-LOOK). For s1 it answers with an error each time:
        // after the third the play is one it does not take, like a play that is refused itself, and s2 goes.
        QFETCH(int, answer);
        Rig r;
        QVERIFY(r.start());
        QCOMPARE(runSql(r.db(), { s(u"DELETE FROM songs") }), QString());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        countPlay(r, s(u"s2"));
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        r.fake.pre = [answer](const FakeSubsonic::Request &q) {
            return q.endpoint == QLatin1String("getSong") && q.query.queryItemValue(s(u"id")) == QLatin1String("s1") ? answer : 0;
        };
        go(r);
        QTRY_COMPARE(sentLog(r), QStringList { s(u"scrobble s2") });
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QTest::qWait(500);
        int asked = 0;
        for (const FakeSubsonic::Request &q : r.fake.requestsTo(s(u"getSong")))
            asked += q.query.queryItemValue(s(u"id")) == QLatin1String("s1") ? 1 : 0;
        QCOMPARE(asked, 3);
        QCOMPARE(sentLog(r).size(), 1);
        QVERIFY(!said.isEmpty());
        QCOMPARE(said.last().at(1).toInt(), 1);
    }

    void theyAreNotForgottenWhileTheFileCannotBeRead()
    {
        // RM-LOOK: another program holds the queue whole. That is not "none is refused": the count stays, and nothing is said.
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        QSignalSpy said(r.plays.get(), &Plays::notTaken);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"whole"));
            db.setDatabaseName(r.db());
            QVERIFY(db.open());
            QVERIFY(QSqlQuery(db).exec(s(u"BEGIN EXCLUSIVE")));
            QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
            QCOMPARE(r.plays->waiting(s(u"n1")).size(), 1);
            r.plays->sendWaiting();
            QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
            QVERIFY(QSqlQuery(db).exec(s(u"ROLLBACK")));
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"whole"));
        for (const QList<QVariant> &each : std::as_const(said))
            QCOMPARE(each.at(1).toInt(), 1); // never 0
        QTest::qWait(400);
        QCOMPARE(sentLog(r).size(), 3);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 1);
    }

    void theLaterChangeWinsWhateverTheCarrysOrder_data()
    {
        QTest::addColumn<bool>("love");
        QTest::addColumn<int>("first"); // of n1, carried first
        QTest::addColumn<int>("second"); // of n3, which could not be read at that carry
        QTest::addColumn<int>("later"); // of n3's change, against n1's, in ms
        QTest::addColumn<QStringList>("left");
        QTest::newRow("the later one is carried last") << false << 2 << 5 << 60000 << QStringList { s(u"1|5") };
        QTest::newRow("the earlier one is carried last") << false << 5 << 2 << -60000 << QStringList { s(u"1|5") };
        QTest::newRow("a Love") << true << 1 << 0 << 60000 << QStringList { s(u"2|0") };
    }
    void theLaterChangeWinsWhateverTheCarrysOrder()
    {
        // Two old names of one server hold a change of the same song each. One file cannot be read at the first carry, so its
        // change comes behind, and is put before. Whatever the order: the owner's last word is what is left to send. The play
        // beside it is not touched.
        QFETCH(bool, love);
        QFETCH(int, first);
        QFETCH(int, second);
        QFETCH(int, later);
        QFETCH(QStringList, left);
        Rig r;
        QVERIFY(r.start());
        r.fake.pre = [](const FakeSubsonic::Request &) { return -1; }; // nothing is taken
        r.plays->setServers({ r.server() });
        QVERIFY(love ? r.plays->setLoved(r.uri(s(u"s1")), first != 0) : r.plays->setRating(r.uri(s(u"s1")), first));
        r.plays->setServers({});
        const QString old = r.remoteData() + s(u"/n3/remote.db");
        QVERIFY(QDir().mkpath(r.remoteData() + s(u"/n3")));
        QVERIFY(QFile::copy(r.db(), old));
        QCOMPARE(runSql(old, { s(u"UPDATE pending SET value = %1, timeMs = timeMs + (%2)").arg(second).arg(later),
                                 s(u"INSERT INTO pending (songId, timeMs) VALUES ('s1', %1)").arg(r.nowMs - 5000) }),
            QString());
        Server again = r.server();
        again.key = s(u"n4");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"whole"));
            db.setDatabaseName(old);
            QVERIFY(db.open());
            QVERIFY(QSqlQuery(db).exec(s(u"BEGIN EXCLUSIVE")));
            r.plays->setServers({ again });
            QVERIFY(QSqlQuery(db).exec(s(u"ROLLBACK")));
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"whole"));
        const QString there = r.remoteData() + s(u"/n4/remote.db");
        const QString changes = s(u"SELECT kind, value FROM pending WHERE kind <> 0 ORDER BY seq");
        QCOMPARE(look(there, changes), QStringList { s(love ? u"2|" : u"1|") + QString::number(first) });
        r.plays->setServers({});
        r.plays->setServers({ again });
        QCOMPARE(look(there, changes), left);
        QCOMPARE(look(there, s(u"SELECT songId FROM pending WHERE kind = 0")), QStringList { s(u"s1") });
    }

    void aCarryTakesItAlong()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
        Server again = r.server();
        again.key = s(u"n2");
        r.plays->setServers({ again });
        r.plays->sendWaiting();
        QCOMPARE(r.plays->refusedCount(s(u"n2")), 1);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0);
        QTest::qWait(300);
        QCOMPARE(sentLog(r).size(), 3);
        r.plays->catalogueSynced(s(u"n2")); // that server's first sync of this run: once more
        QTRY_COMPARE(sentLog(r).size(), 4);
        QTRY_COMPARE(r.plays->refusedCount(s(u"n2")), 1);
        QTest::qWait(500);
        QCOMPARE(sentLog(r).size(), 4);
    }

    void aQueueMadeBeforeIsBroughtUp()
    {
        Rig r;
        QVERIFY(r.start());
        r.plays->setServers({});
        countPlay(r, s(u"s1"));
        QVERIFY(r.plays->setRating(r.uri(s(u"s2")), 4));
        r.plays.reset();
        const QStringList columns = onFile(r.db(), s(u"SELECT group_concat(name) FROM pragma_table_info('pending')")).toString().split(u',');
        for (const QString &name : columns) // those of this package, and the count of N-8a
            if (!QStringList { s(u"seq"), s(u"songId"), s(u"timeMs"), s(u"albumId"), s(u"album"), s(u"albumArtist"), s(u"disc"), s(u"track"), s(u"title"), s(u"kept"), s(u"kind"), s(u"value"), s(u"listId"), s(u"listName"), s(u"listSongs"), s(u"listChanged"), s(u"listBase"), s(u"mbid") }.contains(name))
                QVERIFY(onFile(r.db(), s(u"ALTER TABLE pending DROP COLUMN ") + name).toBool());
        r.make();
        r.fake.pre = refuses(s(u"s1"), 70);
        go(r);
        QTRY_COMPARE(sentLog(r), (QStringList { s(u"scrobble s1"), s(u"scrobble s1"), s(u"scrobble s1"), s(u"setRating s2 4") }));
        QTRY_COMPARE(r.plays->refusedCount(s(u"n1")), 1);
    }

    void aKeyRefusedToAPlayMarksTheServer()
    {
        // RM-REACH: it had answered until now, and refuses the key to a now-playing: Reach says so, once.
        Rig r;
        QVERIFY(r.start());
        Reach reach;
        reach.setServers({ r.server() });
        QSignalSpy refused(&reach, &Reach::keyRefused);
        QSignalSpy changed(&reach, &Reach::changed);
        connect(r.plays.get(), &Plays::heard, &reach, [&reach](const QString &key, bool answered, bool keyRefused) {
            if (answered)
                reach.answered(key, keyRefused);
            else
                reach.noAnswer(key);
        });
        go(r);
        r.queue.playNow({ r.uri(s(u"s1")) }, 0);
        QTRY_COMPARE(r.scrobbles(false).size(), 1);
        QTest::qWait(100);
        QCOMPARE(refused.size(), 0);
        r.fake.authError = 40;
        r.queue.playNow({ r.uri(s(u"s2")) }, 0);
        QTRY_COMPARE(refused.size(), 1);
        QCOMPARE(refused.first().first().toString(), s(u"n1"));
        reach.answered(s(u"n1"), true);
        QCOMPARE(refused.size(), 1);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(r.plays->refusedCount(s(u"n1")), 0); // a refused key is no refusal of a play
    }
};

QTEST_GUILESS_MAIN(RemoteRefusedTest)
#include "tst_remote_refused.moc"
