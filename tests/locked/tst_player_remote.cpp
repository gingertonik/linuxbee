// LOCKED ACCEPTANCE TEST (N-5b: the player hands a remote path to a backend that plays remote). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-READ as N-5b changes it, RM-PLAY). With a backend that does not
// play remote, tst_remote_read's rows stand as they are.
#include <QSignalSpy>
#include <QtTest>

#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/remote.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

class RemoteTape : public AudioBackend {
    Q_OBJECT
public:
    QStringList log;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { }
    void stop() override { log.append(QStringLiteral("stop")); }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &path, double, quint64) override { log.append(QStringLiteral("next ") + path); }
    void clearNext() override { log.append(QStringLiteral("clear")); }
    bool playsRemote() const override { return true; }
};

}

class PlayerRemoteTest : public QObject {
    Q_OBJECT
private slots:
    void aRemoteEntryIsLoadedAndNamedNext();
    void aRemoteEntryIsNotFailedByThePlayer();
};

void PlayerRemoteTest::aRemoteEntryIsLoadedAndNamedNext()
{
    // RM-READ (N-5b), RM-PLAY: the player loads a remote path into a backend that plays remote, and names a
    // remote next file to it, as it does a local one.
    PlayQueue queue;
    RemoteTape tape;
    Player player(&queue, &tape);
    const QString one = remote::songUri(s(u"n1"), s(u"s1"));
    const QString two = remote::songUri(s(u"n1"), s(u"s2"));
    queue.playNow({ one, two }, 0);
    QTRY_VERIFY_WITH_TIMEOUT(tape.log.contains(QStringLiteral("play")), 5000);
    QVERIFY2(tape.log.contains(QStringLiteral("load ") + one), qPrintable(tape.log.join(u'|')));
    QVERIFY2(tape.log.contains(QStringLiteral("next ") + two), qPrintable(tape.log.join(u'|')));
}

void PlayerRemoteTest::aRemoteEntryIsNotFailedByThePlayer()
{
    // RM-READ (N-5b): with such a backend the player reports no failure of its own for a remote entry; any
    // failure is the backend's (RM-PLAY).
    PlayQueue queue;
    RemoteTape tape;
    Player player(&queue, &tape);
    QSignalSpy errors(&player, &Player::playbackError);
    queue.playNow({ remote::songUri(s(u"n1"), s(u"s1")) }, 0);
    QTRY_VERIFY_WITH_TIMEOUT(tape.log.contains(QStringLiteral("play")), 5000);
    QTest::qWait(200);
    QCOMPARE(errors.count(), 0);
    QCOMPARE(player.state(), Player::State::Playing);
}

QTEST_MAIN(PlayerRemoteTest)
#include "tst_player_remote.moc"
