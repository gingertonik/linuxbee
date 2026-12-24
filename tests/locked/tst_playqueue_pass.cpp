// LOCKED ACCEPTANCE TEST (N-9c1a: the queue goes past what cannot be played just now). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/play-queue.md (Q-PASS, Q-NEXT, Q-SHUFFLE, Q-PEEK), player.md (X-ERROR, X-JOIN).
#include <QElapsedTimer>
#include <QSet>
#include <QSignalSpy>
#include <QtTest>

#include "playback/player.h"
#include "playback/playqueue.h"

using namespace linuxbee;

namespace {

QString p(char letter)
{
    return QStringLiteral("/m/%1.flac").arg(QLatin1Char(letter));
}

QStringList paths(const char *letters)
{
    QStringList out;
    for (const char *c = letters; *c; ++c)
        out.append(p(*c));
    return out;
}

// A queue with a set of paths that cannot be played, changed as the window would.
struct Q : PlayQueue {
    QSet<QString> off;
    int asked = 0;
    Q()
    {
        setPassOver([this](const QString &path) {
            ++asked;
            return off.contains(path);
        });
    }
    void cannot(const char *letters)
    {
        const QStringList list = paths(letters);
        off = QSet<QString>(list.cbegin(), list.cend());
        passOverChanged();
    }
    // The letters from here on, by `next(automatic)`, at most `most`.
    QString walk(bool automatic, int most = 20)
    {
        QString out;
        while (out.size() < most && next(automatic) >= 0)
            out += currentPath().at(3);
        return out;
    }
    QString back(int most = 20)
    {
        QString out;
        while (out.size() < most && previous() >= 0)
            out += currentPath().at(3);
        return out;
    }
    QString now() const { return currentPath().mid(3, 1); }
};

// What is foretold, or an empty text for nothing.
QString ahead(const PlayQueue &q)
{
    const auto entry = q.peekNext(true);
    return entry ? entry->path : QString();
}

QString sorted(QString text)
{
    std::sort(text.begin(), text.end());
    return text;
}

struct Dice {
    quint32 x;
    int roll(int below)
    {
        x = x * 1664525u + 1013904223u;
        return int((x >> 8) % quint32(below));
    }
};

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QStringList log;
    quint64 token = 0;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path.mid(3, 1)); }
    void play() override { }
    void pause() override { }
    void stop() override { log.append(QStringLiteral("stop")); }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &path, double, quint64 t) override
    {
        token = t;
        log.append(QStringLiteral("next ") + path.mid(3, 1));
    }
    void clearNext() override { log.append(QStringLiteral("clear")); }
    QStringList take()
    {
        const QStringList out = log;
        log.clear();
        return out;
    }
};

}

class PlayQueuePassTest : public QObject {
    Q_OBJECT
private slots:
    void nextAndPreviousGoPast();
    void repeatAllGoesRoundOnce();
    void repeatOneDoesNotRepeatIt();
    void withNoCurrentEntry();
    void aChosenEntryIsTaken();
    void aRoundKeepsThemForLater();
    void previousUnderShuffleIsRetraced();
    void anAnswerOfNothingChangesNothing();
    void whatIsForetoldIsWhatComes_data();
    void whatIsForetoldIsWhatComes();
    void withNothingPassedOverAllIsAsBefore();
    void aChangeIsNoted();
    void aLongListIsAskedOnce();
    void thePlayerNeverLoadsThem();
    void aChosenSongIsTriedAndTheRestPassed();
    void theNextFileNamedFollows();
};

void PlayQueuePassTest::nextAndPreviousGoPast()
{
    for (const bool automatic : { true, false }) {
        Q q;
        q.playNow(paths("abcdef"), 0);
        q.cannot("bcf");
        QVERIFY(q.hasNext(automatic));
        QCOMPARE(q.walk(automatic), QStringLiteral("de"));
        QCOMPARE(q.now(), QStringLiteral("e")); // f is all that is left: nowhere to go
        QVERIFY(!q.hasNext(automatic));
        QVERIFY(!q.peekNext(automatic));
        QCOMPARE(q.back(), QStringLiteral("da"));
        q.cannot("abc");
        q.setCurrent(3);
        QCOMPARE(q.previous(), -1);
        QCOMPARE(q.now(), QStringLiteral("d"));
    }
}

void PlayQueuePassTest::repeatAllGoesRoundOnce()
{
    Q q;
    q.playNow(paths("abcd"), 1);
    q.setRepeat(PlayQueue::Repeat::All);
    q.cannot("ad");
    QCOMPARE(q.walk(true, 4), QStringLiteral("cbcb"));
    QCOMPARE(q.back(3), QStringLiteral("cbc"));
    q.cannot("abd"); // only the current one is left: it follows itself
    QCOMPARE(q.next(true), 2);
    QCOMPARE(q.previous(), 2);
    q.cannot("abcd");
    for (const bool automatic : { true, false }) {
        QCOMPARE(q.next(automatic), -1);
        QVERIFY(!q.hasNext(automatic));
    }
    QCOMPARE(q.previous(), -1);
    QCOMPARE(q.now(), QStringLiteral("c"));
    q.setShuffle(true, 3);
    QCOMPARE(q.next(true), -1);
    q.cannot("abd");
    QCOMPARE(q.next(true), 2);
}

void PlayQueuePassTest::repeatOneDoesNotRepeatIt()
{
    for (const bool shuffled : { false, true }) {
        Q q;
        q.playNow(paths("abc"), 1);
        q.setRepeat(PlayQueue::Repeat::One);
        q.setShuffle(shuffled, 1);
        q.cannot("ac");
        QCOMPARE(q.next(true), 1); // it can be played, whatever the others are
        QCOMPARE(q.next(false), -1);
        q.cannot("b");
        QCOMPARE(q.next(true), -1);
        QVERIFY(!q.peekNext(true));
        QVERIFY(!q.hasNext(true));
        QVERIFY(q.next(false) >= 0); // the user's own Next goes on
    }
}

void PlayQueuePassTest::withNoCurrentEntry()
{
    Q q;
    q.playNow(paths("abcdef"), 2);
    q.cannot("bd");
    q.removeAt({ 2 }); // the place: between b and d
    QCOMPARE(ahead(q), p('e'));
    QCOMPARE(q.walk(true, 1), QStringLiteral("e"));
    q.setCurrent(2); // d
    q.removeAt({ 2 });
    QCOMPARE(q.back(1), QStringLiteral("a"));
}

void PlayQueuePassTest::aChosenEntryIsTaken()
{
    Q q;
    q.cannot("bc");
    q.playNow(paths("abcd"), 1);
    QCOMPARE(q.now(), QStringLiteral("b"));
    QVERIFY(q.setCurrent(2));
    QCOMPARE(q.now(), QStringLiteral("c"));
    q.setShuffle(true, 5);
    QVERIFY(q.setCurrent(1));
    QCOMPARE(q.now(), QStringLiteral("b"));
}

void PlayQueuePassTest::aRoundKeepsThemForLater()
{
    for (quint32 seed = 1; seed <= 30; ++seed) {
        Q q;
        q.playNow(paths("abcdefgh"), 0);
        q.setShuffle(true, seed);
        q.cannot("ceg");
        const QString first = q.walk(true);
        QCOMPARE(sorted(first), QStringLiteral("bdfh"));
        QCOMPARE(q.next(true), -1);
        q.cannot(""); // the server is back: the rest of the round, each once
        const QString rest = q.walk(true);
        QCOMPARE(sorted(rest), QStringLiteral("ceg"));

        Q twin; // the same round with nothing passed over: the order of each part is the round's
        twin.playNow(paths("abcdefgh"), 0);
        twin.setShuffle(true, seed);
        QString all = twin.walk(true), can, cannot;
        for (const QChar c : std::as_const(all))
            (QStringLiteral("ceg").contains(c) ? cannot : can) += c;
        QCOMPARE(first, can);
        QCOMPARE(rest, cannot);
    }
}

void PlayQueuePassTest::previousUnderShuffleIsRetraced()
{
    for (const bool again : { false, true }) {
        for (quint32 seed = 1; seed <= 10; ++seed) {
            Q q;
            q.playNow(paths("abcdefg"), 0);
            q.setShuffle(true, seed);
            const QString way = QStringLiteral("a") + q.walk(true, 5); // six played, the sixth current
            const QByteArray gone = way.mid(2, 2).toLatin1(); // the third and fourth
            q.cannot(gone.constData());
            QCOMPARE(q.back(), QString(way.at(4)) + way.at(1) + way.at(0));
            QCOMPARE(q.previous(), -1);
            if (!again) { // they can be played again: Next goes the way it came, with them
                q.cannot("");
                QCOMPARE(q.walk(true, 5), way.mid(1));
                continue;
            }
            // Next goes past them too: they wait in the round, and are not on the way back
            QCOMPARE(q.walk(true, 3), QString(way.at(1)) + way.at(4) + way.at(5));
            QCOMPARE(q.back(), QString(way.at(4)) + way.at(1) + way.at(0));
            q.cannot(""); // so what was played is retraced, and then they come, in their order
            QCOMPARE(q.walk(true, 5), QString(way.at(1)) + way.at(4) + way.at(5) + way.at(2) + way.at(3));
        }
    }
}

void PlayQueuePassTest::anAnswerOfNothingChangesNothing()
{
    // Asked for with nothing to go to, a queue goes on afterwards as its twin that was not asked: list, shuffle, and
    // the end of a shuffle round, where a new one would be dealt.
    for (quint32 seed = 0; seed <= 20; ++seed) {
        Q q, twin;
        for (Q *each : { &q, &twin }) {
            each->playNow(paths("abcdef"), 2);
            each->setRepeat(PlayQueue::Repeat::All);
            if (seed > 0) {
                each->setShuffle(true, seed);
                each->walk(true, seed % 2 ? 5 : 2);
            }
            each->cannot("abcdef");
        }
        QSignalSpy entries(&q, &PlayQueue::entriesChanged), current(&q, &PlayQueue::currentChanged),
            next(&q, &PlayQueue::nextChanged);
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(q.next(true), -1);
            QCOMPARE(q.next(false), -1);
            QCOMPARE(q.previous(), -1);
        }
        QCOMPARE(entries.size() + current.size() + next.size(), 0);
        QCOMPARE(q.now(), twin.now());
        q.cannot("");
        twin.cannot("");
        QCOMPARE(q.walk(true, 17), twin.walk(true, 17));
        QCOMPARE(q.back(6), twin.back(6));
    }
}

void PlayQueuePassTest::whatIsForetoldIsWhatComes_data()
{
    QTest::addColumn<int>("seed");
    for (int seed = 1; seed <= 40; ++seed)
        QTest::newRow(qPrintable(QString::number(seed))) << seed;
}

void PlayQueuePassTest::whatIsForetoldIsWhatComes()
{
    // Q-PEEK holds with entries passed over, in every mode and after every kind of call; what comes can be played.
    QFETCH(int, seed);
    Dice dice { quint32(seed) * 7919u };
    Q q;
    q.playNow(paths("abcdefgh"), 0);
    for (int step = 0; step < 400; ++step) {
        const int n = q.count();
        switch (dice.roll(10)) {
        case 0:
            q.playNow(paths(dice.roll(2) ? "abcdefgh" : "ab"), dice.roll(3));
            break;
        case 1:
            q.queueNext(paths(dice.roll(2) ? "xy" : "a"));
            break;
        case 2:
            q.queueLast(paths("z"));
            break;
        case 3:
            q.removeAt({ dice.roll(n + 1) });
            break;
        case 4:
            q.setCurrent(dice.roll(n + 1));
            break;
        case 5:
            q.setRepeat(PlayQueue::Repeat(dice.roll(3)));
            break;
        case 6:
            q.setShuffle(dice.roll(3) > 0, quint32(dice.roll(1000)));
            break;
        case 7: {
            QByteArray off;
            const int in = 1 + dice.roll(6);
            for (const char c : QByteArray("abcdefghxyz"))
                if (dice.roll(in) > 0)
                    off += c;
            q.cannot(off.constData());
            break;
        }
        case 8:
            if (q.previous() >= 0)
                QVERIFY(!q.off.contains(q.currentPath()));
            break;
        default:
            break;
        }
        const bool automatic = dice.roll(2) > 0;
        const auto foretold = q.peekNext(automatic);
        QCOMPARE(q.hasNext(automatic), foretold.has_value());
        const int before = q.currentIndex();
        const int index = q.next(automatic);
        QCOMPARE(index >= 0, foretold.has_value());
        if (index >= 0) {
            QCOMPARE(q.entries().at(index).entryId, foretold->entryId);
            QVERIFY(!q.off.contains(foretold->path));
        } else {
            QCOMPARE(q.currentIndex(), before);
        }
    }
}

void PlayQueuePassTest::withNothingPassedOverAllIsAsBefore()
{
    // A function that always says no, and no function at all: the same steps.
    for (quint32 seed = 0; seed <= 20; ++seed) {
        Q q;
        PlayQueue plain;
        for (PlayQueue *each : { static_cast<PlayQueue *>(&q), &plain }) {
            each->playNow(paths("abcdefg"), 3);
            each->setRepeat(PlayQueue::Repeat(seed % 3));
            if (seed > 0)
                each->setShuffle(true, seed);
        }
        for (int i = 0; i < 40; ++i) {
            const bool automatic = i % 3 > 0;
            QCOMPARE(q.hasNext(automatic), plain.hasNext(automatic));
            if (i % 7 == 6)
                QCOMPARE(q.previous(), plain.previous());
            else
                QCOMPARE(q.next(automatic), plain.next(automatic));
        }
    }
}

void PlayQueuePassTest::aChangeIsNoted()
{
    Q q;
    q.playNow(paths("abc"), 0);
    QSignalSpy next(&q, &PlayQueue::nextChanged), entries(&q, &PlayQueue::entriesChanged),
        current(&q, &PlayQueue::currentChanged);
    q.cannot("b");
    QCOMPARE(next.size(), 1);
    q.setPassOver({});
    QCOMPARE(next.size(), 2);
    QCOMPARE(ahead(q), p('b'));
    QCOMPARE(entries.size() + current.size(), 0);
}

void PlayQueuePassTest::aLongListIsAskedOnce()
{
    // 20,000 songs of a server that is not reached, and one local song that can be played, the last of the round.
    QStringList many;
    for (int i = 0; i < 20000; ++i)
        many.append(QStringLiteral("/r/%1").arg(i));
    many.append(p('z'));
    for (const bool shuffled : { false, true }) {
        PlayQueue q;
        int asked = 0;
        q.playNow(many, 0);
        q.setRepeat(PlayQueue::Repeat::All);
        q.setShuffle(shuffled, 11);
        q.setPassOver([&asked](const QString &path) {
            ++asked;
            return path.startsWith(QLatin1String("/r/"));
        });
        asked = 0;
        QElapsedTimer t;
        t.start();
        QCOMPARE(ahead(q), p('z'));
        QVERIFY2(asked <= 2 * many.size(), qPrintable(QString::number(asked)));
        asked = 0;
        QCOMPARE(q.next(true), 20000);
        QVERIFY2(asked <= 2 * many.size(), qPrintable(QString::number(asked)));
        QVERIFY2(t.elapsed() < 1000, qPrintable(QString::number(t.elapsed())));
    }
    // Four times as many, and none that can be played: the whole round is looked through, each time.
    for (int i = 20000; i < 80000; ++i)
        many.append(QStringLiteral("/r/%1").arg(i));
    PlayQueue q;
    q.playNow(many, 0);
    q.setShuffle(true, 11);
    q.setPassOver([](const QString &) { return true; });
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < 3; ++i)
        QCOMPARE(q.next(true), -1);
    qInfo("three looks through 80,001 entries: %lld ms", t.elapsed());
    QVERIFY2(t.elapsed() < 3000, qPrintable(QString::number(t.elapsed())));
}

void PlayQueuePassTest::thePlayerNeverLoadsThem()
{
    // X-ERROR: passed over is no failure. At the end of what can be played the player stops.
    Q q;
    Tape tape;
    Player player(&q, &tape);
    QSignalSpy errors(&player, &Player::playbackError);
    q.playNow(paths("abcd"), 0);
    q.cannot("bd");
    tape.take();
    emit tape.ended();
    QCOMPARE(player.currentPath(), p('c'));
    QCOMPARE(tape.take(), (QStringList { QStringLiteral("load c"), QStringLiteral("clear") }).mid(0, 1));
    emit tape.ended();
    QCOMPARE(player.state(), Player::State::Stopped);
    QCOMPARE(tape.take(), QStringList { QStringLiteral("stop") });
    QCOMPARE(errors.size(), 0);
}

void PlayQueuePassTest::aChosenSongIsTriedAndTheRestPassed()
{
    // The owner starts a grey song himself: it is given to the backend. It fails: said once, and the player goes on to
    // what can be played; under Repeat One it stops, and does not try it as often as the list is long.
    for (const auto repeat : { PlayQueue::Repeat::Off, PlayQueue::Repeat::One }) {
        Q q;
        Tape tape;
        Player player(&q, &tape);
        QSignalSpy errors(&player, &Player::playbackError);
        q.setRepeat(repeat);
        q.playNow(paths("abcde"), 0);
        q.cannot("bcd");
        q.setCurrent(1);
        QVERIFY(tape.take().contains(QStringLiteral("load b")));
        emit tape.failed(QStringLiteral("no answer"));
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.first().first().toString(), p('b'));
        if (repeat == PlayQueue::Repeat::Off) {
            QCOMPARE(player.currentPath(), p('e'));
            QCOMPARE(player.state(), Player::State::Playing);
        } else {
            QCOMPARE(player.state(), Player::State::Stopped);
            QVERIFY(!tape.take().contains(QStringLiteral("load b")));
        }
    }
}

void PlayQueuePassTest::theNextFileNamedFollows()
{
    // X-JOIN: the server goes, or comes back, while a song plays: the file named to follow it is another, and the join
    // goes on from there.
    Q q;
    Tape tape;
    Player player(&q, &tape);
    q.playNow(paths("abc"), 0);
    QVERIFY(tape.take().contains(QStringLiteral("next b")));
    q.cannot("b");
    QCOMPARE(tape.take(), QStringList { QStringLiteral("next c") });
    q.cannot("bc");
    QCOMPARE(tape.take(), QStringList { QStringLiteral("clear") });
    q.cannot("b");
    QCOMPARE(tape.take(), QStringList { QStringLiteral("next c") });
    q.passOverChanged(); // the same answer: not named again
    QCOMPARE(tape.take(), QStringList());
    emit tape.advanced(tape.token);
    QCOMPARE(player.currentPath(), p('c'));
    QCOMPARE(q.currentIndex(), 2);
}

QTEST_GUILESS_MAIN(PlayQueuePassTest)
#include "tst_playqueue_pass.moc"
