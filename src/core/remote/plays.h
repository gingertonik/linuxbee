#pragma once
#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

#include "playback/player.h"
#include "remote/remote.h"

// LOCKED (N-6). Plays sent to Navidrome: now-playing when a remote song starts, and every counted
// play of one through a persisted queue, in order, with the time it began. Contract:
// docs/spec/remote.md (RM-PLAYS).
namespace linuxbee::remote {

struct PendingPlay {
    QString songId; // as it will be sent: re-matched when its id vanished (RM-PLAYS)
    qint64 timeMs = 0; // when the play began, in ms since 1970 (UTC)
    bool kept = false; // its song is no longer on the server: kept, never sent
};

class Plays : public QObject {
    Q_OBJECT
public:
    // remoteData is <data>/remote: a server's queue is the `pending` table of
    // <remoteData>/<key>/remote.db, beside its catalogue. `now` is the clock (UTC). Nothing is
    // owned.
    Plays(const QString &remoteData, std::function<QDateTime()> now, QObject *parent = nullptr);
    ~Plays() override;

    // RM-PLAY's snapshot: the servers sent to, each with its key, set on the owner's thread. A
    // server not in it is sent nothing; its queue is kept.
    void setServers(const QList<Server> &servers);
    void setTimeoutMs(int ms); // RM-TIMEOUT: 10 s unless set
    void setRetryMs(
        int ms); // after a send with no answer, or a server not reached: 30 s unless set

    // RM-PLAYS: now-playing when a remote entry becomes current; a counted play (X-COUNT) of a
    // remote path written to its server's queue before this returns, then sent. Local paths are
    // never sent anything.
    void watch(Player *player);
    void
    sendWaiting(); // every server's queue, now (the window: at start, after a sync, after a change)

    QList<PendingPlay> waiting(const QString &serverKey) const; // in order, kept ones among them
    int keptCount(const QString &serverKey) const;

    // RM-PLAYS' words: "1 play could not be sent: its song is no longer on the server", "2 plays
    // could not be sent: their songs are no longer on the server".
    static QString notSentWords(int count);

signals:
    void sent(const QString &serverKey, const QString &songId, qint64 timeMs);
    void notSent(const QString &serverKey, int count); // the kept count of that server changed

private:
    struct Private;
    Private *d;
};

}
