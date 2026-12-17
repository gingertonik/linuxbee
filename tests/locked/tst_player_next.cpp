// LOCKED ACCEPTANCE TEST (G-2, the player: it tells the backend what comes next, and moves on at a join
// without loading). Written by the planner, not the builder. The builder makes these pass by changing
// src/, never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/player.md (X-JOIN, X-VOLUME, X-END, X-COUNT). Design: logs/design-13-gapless.md
// G-PLAYER and §8 (changes 1 and 5). The backend is a stand-in that writes down what it is told and
// reports what the test makes it report; no sound, no clock.
#include <QSignalSpy>
#include <QtTest>

#include "playback/player.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QStringList log;
    QList<quint64> tokens; // every token given with setNext, in order
    double given = -1; // the last setVolume
    double gain = -1; // the last setGain
    double nextGain = -1; // the last gain given for the next file (setNext or setNextGain)
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { log.append(QStringLiteral("pause")); }
    void stop() override { log.append(QStringLiteral("stop")); }
    void seek(qint64 ms) override { log.append(QStringLiteral("seek %1").arg(ms)); }
    void setVolume(double linear) override { given = linear; }
    void setGain(double g) override { gain = g; }
    void setNext(const QString &path, double g, quint64 token) override
    {
        log.append(QStringLiteral("next ") + path);
        tokens.append(token);
        nextGain = g;
    }
    void clearNext() override { log.append(QStringLiteral("clear")); }
    void setNextGain(double g) override { nextGain = g; }

    void lasts(qint64 ms) { emit durationChanged(ms); }
    void run(qint64 from, qint64 to)
    {
        for (qint64 ms = from; ms <= to; ms += 1000)
            emit positionChanged(ms);
    }
    void join(quint64 token) { emit advanced(token); }
    QStringList take()
    {
        const QStringList out = log;
        log.clear();
        return out;
    }
};

struct Rig {
    PlayQueue queue;
    Tape tape;
    Player player;
    QSignalSpy track;
    QSignalSpy played;
    QSignalSpy skipped;
    Rig()
        : player(&queue, &tape)
        , track(&player, &Player::trackChanged)
        , played(&player, &Player::playCounted)
        , skipped(&player, &Player::skipCounted)
    {
    }
};

const QStringList kThree = { s(u"/m/a.flac"), s(u"/m/b.flac"), s(u"/m/c.flac") };
const qint64 kLong = 200000;

double factorOf(const QString &path)
{
    return path.endsWith(QLatin1String("a.flac")) ? 0.5 : (path.endsWith(QLatin1String("b.flac")) ? 0.25 : 1.0);
}

}

class PlayerNextTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qRegisterMetaType<linuxbee::Player::State>(); }
    void aStartedTrackNamesTheNext();
    void theLastTrackNamesNone();
    void stopAfterCurrentTakesTheNextBack();
    void volumeMuteAndGainNeverNameTheNextAgain();
    void aQueueEditNamesTheNextOnlyWhenItChanges();
    void aJoinMovesOnWithoutALoad();
    void aJoinOfAnotherTokenLoadsTheQueuesNext();
    void stopAfterCurrentStopsAtAJoinThatCrossed();
    void repeatOneJoinsATrackToItself();
};

void PlayerNextTest::aStartedTrackNamesTheNext()
{
    // The next is named after the load and before the track plays (X-VOLUME: every factor before it sounds).
    Rig r;
    r.player.setTrackVolume(factorOf);
    r.queue.playNow(kThree, 0);
    QCOMPARE(r.tape.take(), QStringList({ s(u"load /m/a.flac"), s(u"next /m/b.flac"), s(u"play") }));
    QCOMPARE(r.tape.gain, 0.5); // X-VOLUME: the playing track's own factor
    QCOMPARE(r.tape.nextGain, 0.25); // and the next one's, given with it
    QCOMPARE(r.tape.given, 1.0); // the user's volume, alone
    r.player.next();
    QCOMPARE(r.tape.take(), QStringList({ s(u"load /m/b.flac"), s(u"next /m/c.flac"), s(u"play") }));
    QCOMPARE(r.tape.tokens.size(), 2);
    QVERIFY(r.tape.tokens.at(0) != r.tape.tokens.at(1)); // a fresh token for each next named
}

void PlayerNextTest::theLastTrackNamesNone()
{
    Rig r;
    r.queue.playNow({ s(u"/m/a.flac") }, 0);
    QCOMPARE(r.tape.take(), QStringList({ s(u"load /m/a.flac"), s(u"play") }));
}

void PlayerNextTest::stopAfterCurrentTakesTheNextBack()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.player.setStopAfterCurrent(true);
    QCOMPARE(r.tape.take(), QStringList({ s(u"clear") }));
    r.player.setStopAfterCurrent(false);
    QCOMPARE(r.tape.take(), QStringList({ s(u"next /m/b.flac") }));
    QCOMPARE(r.tape.tokens.size(), 2);
    QVERIFY(r.tape.tokens.at(0) != r.tape.tokens.at(1));
}

void PlayerNextTest::volumeMuteAndGainNeverNameTheNextAgain()
{
    // Design-13 §8, change 1: a token issued again in the window between handed and heard would start
    // the next file over.
    Rig r;
    r.player.setTrackVolume(factorOf);
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.player.setVolume(0.3);
    r.player.setMuted(true);
    QCOMPARE(r.tape.given, 0.0);
    r.player.setMuted(false);
    QCOMPARE(r.tape.given, 0.3);
    QCOMPARE(r.tape.gain, 0.5);
    r.player.setTrackVolume([](const QString &path) { return path.endsWith(QLatin1String("b.flac")) ? 0.125 : 1.0; });
    QCOMPARE(r.tape.gain, 1.0); // a change of gain mode reaches the playing track
    QCOMPARE(r.tape.nextGain, 0.125); // and the next one, by setNextGain
    QCOMPARE(r.tape.take(), QStringList()); // no next named again, none taken back
    QCOMPARE(r.tape.tokens.size(), 1);
}

void PlayerNextTest::aQueueEditNamesTheNextOnlyWhenItChanges()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.queue.queueLast({ s(u"/m/d.flac") }); // the next is still b
    QCOMPARE(r.tape.take(), QStringList());
    r.queue.removeAt({ 1 }); // b goes: the next is now c
    QCOMPARE(r.tape.take(), QStringList({ s(u"next /m/c.flac") }));
    QCOMPARE(r.tape.tokens.size(), 2);
    QVERIFY(r.tape.tokens.at(0) != r.tape.tokens.at(1));
}

void PlayerNextTest::aJoinMovesOnWithoutALoad()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.lasts(kLong);
    r.tape.run(0, kLong - 1000);
    r.tape.take();
    r.track.clear();
    QVERIFY2(!r.tape.tokens.isEmpty(), "no next was named");
    r.tape.join(r.tape.tokens.last());
    // X-JOIN: X-END's steps without a load. a is counted as played to its end, the queue moves on, the
    // track changes, and the following one is named.
    QCOMPARE(r.played.size(), 1);
    QCOMPARE(r.played.first().at(0).toString(), s(u"/m/a.flac"));
    QCOMPARE(r.queue.currentIndex(), 1);
    QCOMPARE(r.player.currentPath(), s(u"/m/b.flac"));
    QCOMPARE(r.track.size(), 1);
    QCOMPARE(r.track.first().at(0).toString(), s(u"/m/b.flac"));
    QCOMPARE(r.player.positionMs(), 0);
    QVERIFY(r.player.state() == Player::State::Playing);
    QCOMPARE(r.tape.take(), QStringList({ s(u"next /m/c.flac") })); // no load, no play
    // b's own reports now: its length, then its positions; and it counts as its own play.
    r.tape.lasts(kLong);
    QCOMPARE(r.player.durationMs(), kLong);
    r.tape.run(0, kLong - 1000);
    r.tape.join(r.tape.tokens.last());
    QCOMPARE(r.played.size(), 2);
    QCOMPARE(r.player.currentPath(), s(u"/m/c.flac"));
}

void PlayerNextTest::aJoinOfAnotherTokenLoadsTheQueuesNext()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    QVERIFY2(!r.tape.tokens.isEmpty(), "no next was named");
    r.tape.join(r.tape.tokens.last() + 1000); // not the next this player named: a crossed edit
    QCOMPARE(r.player.currentPath(), s(u"/m/b.flac"));
    QCOMPARE(r.tape.take(), QStringList({ s(u"load /m/b.flac"), s(u"next /m/c.flac"), s(u"play") }));
}

void PlayerNextTest::stopAfterCurrentStopsAtAJoinThatCrossed()
{
    // The flag set within the last moment before the join: clearNext came too late, and the join was heard.
    Rig r;
    QSignalSpy flag(&r.player, &Player::stopAfterCurrentChanged);
    r.queue.playNow(kThree, 0);
    QVERIFY2(!r.tape.tokens.isEmpty(), "no next was named");
    const quint64 token = r.tape.tokens.last();
    r.player.setStopAfterCurrent(true);
    r.tape.take();
    r.tape.join(token);
    QCOMPARE(r.tape.take(), QStringList({ s(u"stop") }));
    QVERIFY(r.player.state() == Player::State::Stopped);
    QVERIFY(!r.player.stopAfterCurrent());
    QCOMPARE(flag.last().at(0).toBool(), false);
}

void PlayerNextTest::repeatOneJoinsATrackToItself()
{
    Rig r;
    r.queue.setRepeat(PlayQueue::Repeat::One);
    r.queue.playNow(kThree, 0);
    QCOMPARE(r.tape.take(), QStringList({ s(u"load /m/a.flac"), s(u"next /m/a.flac"), s(u"play") }));
    r.tape.lasts(kLong);
    r.tape.run(0, kLong - 1000);
    r.track.clear();
    QVERIFY2(!r.tape.tokens.isEmpty(), "no next was named");
    r.tape.join(r.tape.tokens.last());
    QCOMPARE(r.played.size(), 1); // counted once per pass
    QCOMPARE(r.track.size(), 0); // the same entry: no track change
    QCOMPARE(r.player.currentPath(), s(u"/m/a.flac"));
    QCOMPARE(r.tape.take(), QStringList({ s(u"next /m/a.flac") })); // and named again, with a new token
    QCOMPARE(r.tape.tokens.size(), 2);
    QVERIFY(r.tape.tokens.at(0) != r.tape.tokens.at(1));
}

QTEST_MAIN(PlayerNextTest)
#include "tst_player_next.moc"
