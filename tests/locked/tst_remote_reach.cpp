// LOCKED ACCEPTANCE TEST (N-9d: a server that does not answer is tried again, lightly). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-REACH, RM-STATE, RM-AUTH). Every request goes to the fake (RM-ONLY is 127.0.0.1).
#include <QDir>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <memory>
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

Server serverOf(const FakeSubsonic &fake, const QString &key = QStringLiteral("n1"))
{
    return { key, fake.url(), fake.key };
}

struct Rig {
    FakeSubsonic fake;
    Reach reach;
    QSignalSpy changed { &reach, &Reach::changed };
    QSignalSpy back { &reach, &Reach::back };
    QSignalSpy refused { &reach, &Reach::keyRefused };
    bool start()
    {
        reach.setEveryMs(150);
        reach.setTimeoutMs(1000);
        if (!fake.listen())
            return false;
        reach.setServers({ serverOf(fake) });
        return true;
    }
    int pings() const { return int(fake.requestsTo(s(u"ping")).size()); }
};

// A backend that plays remote and says nothing by itself.
class Quiet : public AudioBackend {
    Q_OBJECT
public:
    void load(const QString &) override { }
    void play() override { }
    void pause() override { }
    void stop() override { }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &, double, quint64) override { }
    bool playsRemote() const override { return true; }
};

}

class RemoteReachTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void nothingIsAskedOfAServerThatAnswers();
    void aServerNotReachedIsTriedUntilItAnswers();
    void onlyOneTryAtATime();
    void aRefusedKeyIsTriedNoMore();
    void aProxysPageIsNotItsAnswer_data();
    void aProxysPageIsNotItsAnswer();
    void anAnswerElsewhereClearsIt();
    void aServerTakenOutIsForgotten();
    void eachServerIsOnItsOwn();
    void playsSayWhatTheyHeard();
    void aSyncSaysWhenItGotNoAnswer_data();
    void aSyncSaysWhenItGotNoAnswer();
};

void RemoteReachTest::nothingIsAskedOfAServerThatAnswers()
{
    // RM-REACH: not at the start, nor after an answer; and nothing is said of a state that did not change.
    Rig r;
    QVERIFY(r.start());
    QVERIFY(!r.reach.notReached(s(u"n1")));
    QTest::qWait(500);
    r.reach.answered(s(u"n1"));
    QCOMPARE(r.refused.size(), 0);
    r.reach.answered(s(u"n1"), true); // (N-7c) a key refused by a server that had answered: said, once
    r.reach.answered(s(u"n1"), true);
    QTest::qWait(400);
    QCOMPARE(r.fake.requests.size(), 0);
    QCOMPARE(r.refused.size(), 1);
    QCOMPARE(r.changed.size() + r.back.size(), 0);
    r.reach.noAnswer(s(u"n9")); // no such server
    QVERIFY(!r.reach.notReached(s(u"n9")));
    QTest::qWait(300);
    QCOMPARE(r.fake.requests.size(), 0);
    QCOMPARE(r.changed.size(), 0);
}

void RemoteReachTest::aServerNotReachedIsTriedUntilItAnswers()
{
    // RM-REACH: one ping each time, a form POST with the key in its body only; the wait before the first too. When it
    // answers: said once, and nothing more is asked.
    Rig r;
    QVERIFY(r.start());
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; }; // closed with no answer
    r.reach.noAnswer(s(u"n1"));
    QVERIFY(r.reach.notReached(s(u"n1")));
    QCOMPARE(r.changed.size(), 1);
    QCOMPARE(r.changed.first(), (QVariantList { s(u"n1"), true }));
    QTest::qWait(60);
    QCOMPARE(r.pings(), 0);
    r.reach.noAnswer(s(u"n1")); // heard again: no second timer, nothing said
    QTRY_VERIFY(r.pings() >= 3);
    QVERIFY(r.reach.notReached(s(u"n1")));
    QCOMPARE(r.changed.size(), 1);
    QCOMPARE(r.fake.requests.size(), r.pings());
    for (const FakeSubsonic::Request &x : std::as_const(r.fake.requests)) {
        QCOMPARE(x.method, QByteArray("POST"));
        QVERIFY(!x.urlQuery.hasQueryItem(s(u"apiKey")));
    }
    r.fake.pre = nullptr;
    QTRY_COMPARE(r.back.size(), 1);
    QCOMPARE(r.back.first(), (QVariantList { s(u"n1") }));
    QVERIFY(!r.reach.notReached(s(u"n1")));
    QCOMPARE(r.changed.size(), 2);
    QCOMPARE(r.changed.last(), (QVariantList { s(u"n1"), false }));
    const int asked = r.pings();
    QTest::qWait(500);
    QCOMPARE(r.pings(), asked);
    QCOMPARE(r.back.size(), 1);
    QCOMPARE(r.refused.size(), 0);
}

void RemoteReachTest::onlyOneTryAtATime()
{
    // RM-REACH: the server takes a request and says nothing: the next try waits for this one's end, and its wait.
    Rig r;
    QVERIFY(r.start());
    r.fake.delayMs = 5000;
    QElapsedTimer t;
    t.start();
    r.reach.noAnswer(s(u"n1"));
    QTest::qWait(900); // the first is on its way since 150 ms, for 1,000
    QCOMPARE(r.pings(), 1);
    QTRY_COMPARE(r.pings(), 2);
    QVERIFY2(t.elapsed() >= 1200, qPrintable(QString::number(t.elapsed())));
}

void RemoteReachTest::aRefusedKeyIsTriedNoMore()
{
    // RM-REACH, RM-AUTH: it answers, and refuses the key: it is reached, that is said, it is not "back", and not tried
    // again. The same when another request was refused.
    for (const bool elsewhere : { false, true }) {
        Rig r;
        QVERIFY(r.start());
        r.fake.authError = 40;
        r.reach.noAnswer(s(u"n1"));
        if (elsewhere)
            r.reach.answered(s(u"n1"), true);
        QTRY_COMPARE(r.refused.size(), 1);
        QVERIFY(!r.reach.notReached(s(u"n1")));
        QTest::qWait(500);
        QCOMPARE(r.pings(), elsewhere ? 0 : 1);
        QCOMPARE(r.back.size(), 0);
        QCOMPARE(r.refused.size(), 1);
    }
}

void RemoteReachTest::aProxysPageIsNotItsAnswer_data()
{
    QTest::addColumn<int>("status");
    for (const int status : { 200, 401, 404, 502 })
        QTest::newRow(qPrintable(QString::number(status))) << status;
}

void RemoteReachTest::aProxysPageIsNotItsAnswer()
{
    // RM-REACH: a page that is not Navidrome's leaves the server not reached, and it is tried on.
    QFETCH(int, status);
    Rig r;
    QVERIFY(r.start());
    r.fake.pre = [status](const FakeSubsonic::Request &) { return -status; };
    r.reach.noAnswer(s(u"n1"));
    QTRY_VERIFY(r.pings() >= 3);
    QVERIFY(r.reach.notReached(s(u"n1")));
    QCOMPARE(r.back.size() + r.refused.size(), 0);
    r.fake.pre = nullptr;
    QTRY_COMPARE(r.back.size(), 1);
}

void RemoteReachTest::anAnswerElsewhereClearsIt()
{
    // RM-REACH: a sync or a send was answered before the try: it is back at once, and the try is not made.
    Rig r;
    QVERIFY(r.start());
    r.reach.noAnswer(s(u"n1"));
    r.reach.answered(s(u"n1"));
    QCOMPARE(r.back.size(), 1);
    QVERIFY(!r.reach.notReached(s(u"n1")));
    QTest::qWait(500);
    QCOMPARE(r.pings(), 0);
    // while a try is on its way: its late end changes nothing
    r.fake.delayMs = 400;
    r.reach.noAnswer(s(u"n1"));
    QTRY_COMPARE(r.pings(), 1);
    r.reach.answered(s(u"n1"));
    QCOMPARE(r.back.size(), 2);
    QTest::qWait(900);
    QCOMPARE(r.back.size(), 2);
    QCOMPARE(r.pings(), 1);
    QVERIFY(!r.reach.notReached(s(u"n1")));
}

void RemoteReachTest::aServerTakenOutIsForgotten()
{
    // RM-REACH: taken out of the snapshot it is tried no more, and there again it is as new. The same server given
    // again keeps its state and its wait; one with another key begins anew.
    Rig r;
    QVERIFY(r.start());
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    r.reach.noAnswer(s(u"n1"));
    for (int i = 0; i < 10; ++i) { // the window gives the snapshot often
        r.reach.setServers({ serverOf(r.fake) });
        QTest::qWait(50);
    }
    QVERIFY(r.reach.notReached(s(u"n1")));
    QVERIFY(r.pings() >= 2);
    r.reach.setServers({});
    QVERIFY(!r.reach.notReached(s(u"n1")));
    const int asked = r.pings();
    QTest::qWait(500);
    QVERIFY(r.pings() <= asked);
    r.reach.setServers({ serverOf(r.fake) });
    QVERIFY(!r.reach.notReached(s(u"n1")));
    r.reach.noAnswer(s(u"n1"));
    Server other = serverOf(r.fake);
    other.apiKey = s(u"nds_AnotherKey");
    r.reach.setServers({ other });
    QVERIFY(!r.reach.notReached(s(u"n1")));
    QTest::qWait(400);
    QCOMPARE(r.pings(), asked);
    QCOMPARE(r.back.size(), 0);
    QCOMPARE(r.changed.last(), (QVariantList { s(u"n1"), false }));
}

void RemoteReachTest::eachServerIsOnItsOwn()
{
    Rig r;
    FakeSubsonic other;
    QVERIFY(r.start());
    QVERIFY(other.listen());
    r.reach.setServers({ serverOf(r.fake), serverOf(other, s(u"n2")) });
    r.fake.pre = [](const FakeSubsonic::Request &) { return -1; };
    other.pre = r.fake.pre;
    r.reach.noAnswer(s(u"n1"));
    r.reach.noAnswer(s(u"n2"));
    QTRY_VERIFY(r.pings() >= 2 && other.requestsTo(s(u"ping")).size() >= 2);
    other.pre = nullptr;
    QTRY_COMPARE(r.back.size(), 1);
    QCOMPARE(r.back.first().at(0).toString(), s(u"n2"));
    QVERIFY(r.reach.notReached(s(u"n1")));
    const int asked = r.pings();
    QTRY_VERIFY(r.pings() > asked);
}

void RemoteReachTest::playsSayWhatTheyHeard()
{
    // RM-REACH: what Plays sends (here: a now-playing) says whether Navidrome answered; an answer that is neither its
    // own nor a gateway's says nothing, and so does a request let go of.
    QTemporaryDir dir;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    PlayQueue queue;
    Quiet backend;
    Player player(&queue, &backend);
    Plays plays(dir.path(), [] { return QDateTime::fromMSecsSinceEpoch(1797700000000, QTimeZone::UTC); });
    plays.setTimeoutMs(500);
    plays.watch(&player);
    plays.setServers({ serverOf(fake) });
    QSignalSpy heard(&plays, &Plays::heard);
    int song = 0;
    const auto playOne = [&] {
        heard.clear();
        queue.playNow({ songUri(s(u"n1"), s(u"s%1").arg(song++ % 5)) }, 0);
    };
    playOne();
    QTRY_COMPARE(heard.size(), 1);
    QCOMPARE(heard.first(), (QVariantList { s(u"n1"), true, false }));
    for (const int what : { -1, -502, -503, -504 }) {
        fake.pre = [what](const FakeSubsonic::Request &) { return what; };
        playOne();
        QTRY_COMPARE(heard.size(), 1);
        QCOMPARE(heard.first(), (QVariantList { s(u"n1"), false, false }));
    }
    fake.pre = [](const FakeSubsonic::Request &) { return -404; };
    playOne();
    QTest::qWait(300);
    QCOMPARE(heard.size(), 0);
    fake.pre = nullptr;
    fake.delayMs = 2000; // none in time
    playOne();
    QTRY_COMPARE(heard.size(), 1);
    QCOMPARE(heard.first(), (QVariantList { s(u"n1"), false, false }));
    playOne();
    QTest::qWait(100);
    plays.setServers({}); // let go of
    QTest::qWait(700);
    QCOMPARE(heard.size(), 0);
    fake.delayMs = 0;
    fake.authError = 40;
    plays.setServers({ serverOf(fake) });
    playOne();
    QTRY_COMPARE(heard.size(), 1);
    QCOMPARE(heard.first(), (QVariantList { s(u"n1"), true, true }));
}

void RemoteReachTest::aSyncSaysWhenItGotNoAnswer_data()
{
    QTest::addColumn<int>("what"); // the fake's `pre`, but: 1 a closed port, 2 silence
    QTest::addColumn<bool>("none");
    QTest::newRow("a server that is off") << 1 << true;
    QTest::newRow("no answer in time") << 2 << true;
    QTest::newRow("closed with no answer") << -1 << true;
    for (const int status : { 502, 503, 504 })
        QTest::newRow(qPrintable(QString::number(status))) << -status << true;
    QTest::newRow("500") << -500 << false;
    QTest::newRow("a page") << -200 << false;
    QTest::newRow("the key refused") << 40 << false;
    QTest::newRow("another error") << 9999 << false;
    QTest::newRow("answered") << 0 << false;
}

void RemoteReachTest::aSyncSaysWhenItGotNoAnswer()
{
    // RM-REACH: said by the report as a fact, whatever its words.
    QFETCH(int, what);
    QFETCH(bool, none);
    QTemporaryDir dir;
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    Server server = serverOf(fake);
    if (what == 1) {
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost, 0));
        server.address.setPort(closed.serverPort());
        closed.close();
    } else if (what == 2) {
        fake.delayMs = 5000;
    } else if (what != 0) {
        fake.pre = [what](const FakeSubsonic::Request &) { return what; };
    }
    Catalogue catalogue;
    QVERIFY(catalogue.open(dir.path() + s(u"/remote.db"), s(u"n1"), nullptr));
    Sync run(server, &catalogue);
    run.setTimeoutMs(500);
    std::optional<SyncReport> report;
    connect(&run, &Sync::finished, &run, [&report](const SyncReport &r) { report = r; });
    run.start();
    QTRY_VERIFY(report);
    QCOMPARE(report->completed, what == 0);
    QCOMPARE(report->noAnswer, none);
    QCOMPARE(report->refused.isEmpty(), what == 0);
}

QTEST_GUILESS_MAIN(RemoteReachTest)
#include "tst_remote_reach.moc"
