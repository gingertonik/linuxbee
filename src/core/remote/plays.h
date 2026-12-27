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
    bool kept = false; // its song is no longer on the server, or the server refused it (N-7c)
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
    // RM-PLAYS (round 2): a sync of this server completed in this run. Until then its queue is sent
    // nothing (its ids may have changed while linuxBee was closed, and the server would take a
    // stale one and drop the play); only now-playing goes. Also says notSent again when plays are
    // kept, so it is said after the sync's own words.
    void catalogueSynced(const QString &serverKey);

    // RM-RATE (N-7a): a remote song's rating, in whole stars 0-5 (0 clears), and its Love (the
    // server's star). Refused (false, nothing changed or queued): a half star or a value out of
    // range, a local path, a song its catalogue does not hold. Otherwise the catalogue shows it at
    // once, and the change is written to the same queue as the plays before this returns, then sent
    // in that queue's order (setRating; star or unstar).
    bool setRating(const QString &path, double stars);
    bool setLoved(const QString &path, bool loved);
    // RM-RATE: Ban has no server counterpart: refused for a remote song (false), and nothing is
    // done.
    bool setBanned(const QString &path);

    // RM-LISTS (N-8a): an owned list's edit (add, remove, move, rename) as its whole new song list
    // and name, shown in the catalogue at once and queued, before this returns, with the `changed`
    // it began from. Sent in the queue's order as one createPlaylist with playlistId, once
    // getPlaylist shows the list unchanged since. Refused (false, *error set, nothing changed): a
    // list the catalogue does not hold, a read-only one, a song it does not hold.
    bool replacePlaylist(const QString &serverKey, const QString &playlistId, const QString &name,
        const QStringList &songIds, QString *error = nullptr);
    // RM-LISTS: the same for deleting an owned list (deletePlaylist).
    bool deletePlaylist(
        const QString &serverKey, const QString &playlistId, QString *error = nullptr);
    // RM-LISTS, "Copy to Navidrome": a new server list named `name` of the songs matching the
    // tracks (album, disc, track; a missing disc is 1), queued. *unmatched is how many had no
    // match. Refused when none match.
    bool copyToServer(const QString &serverKey, const QString &name,
        const QList<LibraryTrack> &tracks, int *unmatched = nullptr, QString *error = nullptr);

    // RM-LISTS: an edit not sent because the server's list had changed meanwhile, kept beside the
    // catalogue.
    struct KeptList {
        QString playlistId;
        QString name; // keptListName of the edit's name
        QStringList songIds;
    };
    QList<KeptList> keptLists(const QString &serverKey) const;
    static QString keptListName(
        const QString &name); // "Name (edited on <this computer's name>, not sent)"

    QList<PendingPlay> waiting(const QString &serverKey) const; // in order, kept ones among them
    int keptCount(const QString &serverKey) const;
    // RM-REFUSED (N-7c): how many plays, ratings and Loves of that server it refused three times:
    // kept, not among keptCount's, and sent once more in the next run, or after a day.
    int refusedCount(const QString &serverKey) const;
    // "Navidrome did not take 1 play or rating: it is kept, and tried again later", "Navidrome did
    // not take 2 plays or ratings: they are kept, and tried again later". Empty for 0.
    static QString notTakenWords(int count);

    // RM-PLAYS' words: "1 play could not be sent: its song is no longer on the server", "2 plays
    // could not be sent: their songs are no longer on the server".
    static QString notSentWords(int count);
    // RM-PLAYS (round 2): "1 play could not be saved: it is sent as soon as it can be, and lost if
    // linuxBee closes first", "2 plays could not be saved: they are sent as soon as they can be,
    // and lost if linuxBee closes first".
    static QString notWrittenWords(int count);
    // (N-7c round 2) The status bar's one line for all three, over all servers: what may be lost
    // first (notWritten, notTaken, notSent), ". " between them. Empty when all are 0.
    static QString statusWords(int notWritten, int notTaken, int notSent);

signals:
    void sent(const QString &serverKey, const QString &songId, qint64 timeMs);
    void notSent(const QString &serverKey, int count); // the kept count of that server changed
    // RM-REFUSED (N-7c): refusedCount of that server changed; and again after each completed sync
    // while it is not 0. (round 2) Without the plays held in memory only: those are notWritten's,
    // and are said here when the file has them.
    void notTaken(const QString &serverKey, int count);
    void listNotSent(
        const QString &serverKey, const QString &words); // RM-LISTS: an edit met a changed list
    // RM-PLAYS (round 2): how many plays of that server are held in memory only, its queue not
    // taking them (a full disk, a second writer); said when it changes, 0 once every one is
    // written.
    void notWritten(const QString &serverKey, int count);
    // RM-REACH (N-9d): after each request this made (a now-playing too): Navidrome answered,
    // whatever it said, and whether it refused the key; or there was no answer (no connection, none
    // in time, or a gateway's 502, 503 or 504). Said of nothing else: not of a request let go of,
    // nor of another answer that is not Navidrome's.
    void heard(const QString &serverKey, bool answered, bool keyRefused);

private:
    struct Private;
    Private *d;
};

}
