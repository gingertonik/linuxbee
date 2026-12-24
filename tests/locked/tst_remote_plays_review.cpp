// LOCKED ACCEPTANCE TEST (N-6 review, proposed by the reviewer: a play counted while remote.db cannot be
// written). The builder makes these pass by changing src/, never by editing this file.
//
// Expected values: docs/spec/remote.md (RM-PLAYS: "no play is lost"). The rig is tst_remote_plays.cpp's own.
#include <QDir>
#include <QElapsedTimer>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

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

// (review rvn6) A writer that holds remote.db (BEGIN IMMEDIATE, as a sync's transaction or a second linuxBee
// does) for as long as this lives: every write of the queue waits out its busy time and fails.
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

class RemotePlaysReviewTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aPlayCountedWhileTheQueueCannotBeWrittenIsStillSent();
    void aPlayCountedWhileTheQueueCannotBeWrittenIsWrittenOnceItCanBe();
};

void RemotePlaysReviewTest::aPlayCountedWhileTheQueueCannotBeWrittenIsStillSent()
{
    // RM-PLAYS (no play lost): remote.db is held by another writer when the play is counted, and stays held. The
    // play is not lost: it is sent, with the time it began.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.server() });
    const qint64 t0 = r.nowMs;
    r.queue.playNow({ r.uri(s(u"s1")) }, 0);
    QTRY_VERIFY(!r.player.currentPath().isEmpty());
    Hold hold(r.db());
    QVERIFY(hold.ok);
    r.tape.hearWhole();
    r.nowMs += 60000;
    r.tape.end();
    QTRY_COMPARE_WITH_TIMEOUT(r.scrobbles(), (Sent { { s(u"s1"), t0 } }), 20000);
}

void RemotePlaysReviewTest::aPlayCountedWhileTheQueueCannotBeWrittenIsWrittenOnceItCanBe()
{
    // RM-PLAYS (no play lost): two plays counted while remote.db is held and the server is not reached are kept;
    // once the file can be written they are in the queue (a later start finds them), and sent in order.
    Rig r;
    QVERIFY(r.start());
    r.plays->setServers({ r.unreached() });
    const qint64 t0 = r.nowMs;
    {
        Hold hold(r.db());
        QVERIFY(hold.ok);
        for (const char16_t *id : { u"s1", u"s2" }) {
            r.queue.playNow({ r.uri(s(id)) }, 0);
            QTRY_COMPARE_WITH_TIMEOUT(r.player.currentPath(), r.uri(s(id)), 15000);
            r.tape.hearWhole();
            r.nowMs += 60000;
            r.tape.end();
            QTest::qWait(100);
        }
    }
    r.plays->sendWaiting();
    QTRY_COMPARE_WITH_TIMEOUT(r.plays->waiting(s(u"n1")).size(), 2, 15000);
    r.plays.reset();
    r.make();
    const QList<PendingPlay> kept = r.plays->waiting(s(u"n1"));
    QCOMPARE(kept.size(), 2);
    QCOMPARE(kept.value(0).songId, s(u"s1"));
    QCOMPARE(kept.value(0).timeMs, t0);
    QCOMPARE(kept.value(1).songId, s(u"s2"));
    QCOMPARE(kept.value(1).timeMs, t0 + 60000);
    r.plays->setServers({ r.server() });
    r.plays->sendWaiting();
    QTRY_COMPARE_WITH_TIMEOUT(r.scrobbles(), (Sent { { s(u"s1"), t0 }, { s(u"s2"), t0 + 60000 } }), 15000);
}

QTEST_GUILESS_MAIN(RemotePlaysReviewTest)
#include "tst_remote_plays_review.moc"
