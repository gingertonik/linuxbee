// LOCKED ACCEPTANCE TEST (G-2 round 2: the player names the queue's next also when the queue has no
// current entry). Written by the reviewer of fix-g2 and taken by the planner as it was proved
// (logs/review-g2-r1/proposed/). The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/player.md X-JOIN ("the player tells the backend what the queue would play
// next by itself (peekNext(true))") and X-END (at a track's end the queue moves on with next(true), which
// starts from the remembered place when nothing is current). PlayQueue::clear() and removeAt() of the
// current entry leave the queue with no current entry while the track goes on playing (X-QUEUE: "nothing
// current changes nothing here"). The backend must then be told what next(true) will pick, or nothing.
// On fix-g2 7d87d02 the player says nothing: the backend joins the old next, and at `advanced` the player
// moves the queue to another entry than the one sounding (measured end to end: the whole of B heard
// while the window, MPRIS and the play count say C).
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
    QList<quint64> tokens;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { log.append(QStringLiteral("pause")); }
    void stop() override { log.append(QStringLiteral("stop")); }
    void seek(qint64 ms) override { log.append(QStringLiteral("seek %1").arg(ms)); }
    void setVolume(double) override { }
    void setGain(double) override { }
    void setNext(const QString &path, double, quint64 token) override
    {
        log.append(QStringLiteral("next ") + path);
        tokens.append(token);
    }
    void clearNext() override { log.append(QStringLiteral("clear")); }
    void setNextGain(double) override { }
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
    Rig()
        : player(&queue, &tape)
        , track(&player, &Player::trackChanged)
        , played(&player, &Player::playCounted)
    {
    }
};

const QStringList kThree = { s(u"/m/a.flac"), s(u"/m/b.flac"), s(u"/m/c.flac") };

}

class PlayerNextNoCurrentTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qRegisterMetaType<linuxbee::Player::State>(); }
    void aClearedQueueTakesTheNextBack();
    void theCurrentEntryRemovedKeepsTheNextItWouldPlay();
    void anEditAfterTheCurrentWentNamesWhatTheQueueWillPlay();
};

void PlayerNextNoCurrentTest::aClearedQueueTakesTheNextBack()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.queue.clear(); // a plays on; the queue would play nothing after it
    QCOMPARE(r.tape.take(), QStringList({ s(u"clear") }));
}

void PlayerNextNoCurrentTest::theCurrentEntryRemovedKeepsTheNextItWouldPlay()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.queue.removeAt({ 0 }); // a leaves the queue and plays on; next(true) still picks b
    QCOMPARE(r.tape.take(), QStringList()); // b is named already: nothing to tell
    r.tape.join(r.tape.tokens.last());
    QCOMPARE(r.player.currentPath(), s(u"/m/b.flac"));
    QCOMPARE(r.queue.currentPath(), s(u"/m/b.flac"));
}

void PlayerNextNoCurrentTest::anEditAfterTheCurrentWentNamesWhatTheQueueWillPlay()
{
    Rig r;
    r.queue.playNow(kThree, 0);
    r.tape.take();
    r.queue.removeAt({ 0 }); // a goes from the queue, plays on
    r.queue.removeAt({ 0 }); // then b: next(true) now picks c
    QCOMPARE(r.tape.take(), QStringList({ s(u"next /m/c.flac") }));
    r.tape.join(r.tape.tokens.last()); // the backend joined what it was told
    QCOMPARE(r.player.currentPath(), s(u"/m/c.flac")); // and the player says the same file
    QCOMPARE(r.queue.currentPath(), s(u"/m/c.flac"));
}

QTEST_MAIN(PlayerNextNoCurrentTest)
#include "tst_player_next_nocurrent.moc"
