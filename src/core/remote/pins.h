#pragma once
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

#include "remote/remote.h"

// LOCKED (N-9b1). Albums and playlists kept on this computer: what is pinned, and the whole copies
// of its songs. Contract: docs/spec/remote.md (RM-PIN). It writes and deletes files, in
// <remoteData>/<key>/files/ and nowhere else.
namespace linuxbee::remote {

class Pins : public QObject {
    Q_OBJECT
public:
    enum class Kind { Album, Playlist };
    struct Pinned {
        Kind kind = Kind::Album;
        QString id, name, artist; // the artist of an album; empty for a playlist
        int songs = 0; // how many songs it holds (a song twice in a list is one)
        int whole = 0; // how many of them have a whole copy
        bool gone = false; // no longer on the server: kept until it is unpinned
    };

    // remoteData is <data>/remote: pins are kept in <remoteData>/<key>/remote.db, beside the
    // catalogue, and the copies in <remoteData>/<key>/files/. Nothing is fetched before setServers.
    explicit Pins(const QString &remoteData, QObject *parent = nullptr);
    ~Pins() override; // a fetch under way is ended, and leaves no half copy

    // RM-PLAY's snapshot, on the owner's thread. A server not in it is asked nothing, and its pins
    // and copies stay. Those of a server that was removed go to one added with the same address
    // (RM-PIN, carried).
    void setServers(const QList<Server> &servers);
    void setCapBytes(qint64 bytes); // all servers' copies together: 20 GB (20 x 10^9) unless set
    // For tests: how many bytes the drive holding `folder` has free (asked of the system unless
    // set), and how many of them are left alone (10^9 unless set).
    void setDriveRoom(std::function<qint64(const QString &folder)> freeBytes, qint64 margin);
    void setTimeoutMs(int ms); // RM-TIMEOUT, of silence: 10 s unless set
    void setRetryMs(int ms); // after a fetch that broke off: 30 s unless set; doubled each time the
                             // same song's does, to an hour at most

    // RM-PIN: refused (false, the words in *error, nothing kept) when the catalogue has no such
    // album or playlist, when it does not fit the cap or the drive, or when files/ cannot be used.
    bool pin(const QString &serverKey, Kind kind, const QString &id, QString *error = nullptr);
    void unpin(const QString &serverKey, Kind kind,
        const QString &id); // its copies go, but for songs of another pin
    QList<Pinned> pins(const QString &serverKey) const; // albums, then playlists, by name

    // The whole copy of a remote song, a file to open; empty when there is none. From any thread.
    QString localCopy(const QString &path) const;
    // The room the whole copies take: one server's, or every server's (removed ones too) for an
    // empty key.
    qint64 bytesHeld(const QString &serverKey = QString()) const;

    // RM-PIN: a sync of this server ended. Pins follow the catalogue; copies are removed only on
    // the report's proof.
    void catalogueSynced(const QString &serverKey, const linuxbee::remote::SyncReport &report);

    // RM-PIN's words. "This needs 3.1 GB, and 1.2 GB of the 20.0 GB for kept songs is left."
    static QString capWords(qint64 need, qint64 left, qint64 cap);
    // "This needs 3.1 GB, and the disk has 1.2 GB to spare."
    static QString driveWords(qint64 need, qint64 spare);
    // "1 kept song is no longer on the server", "2 kept songs are no longer on the server".
    static QString goneWords(int count);
    // "1 song of a pinned list does not fit, and is not kept", "2 songs of pinned lists do not fit,
    // and are not kept".
    static QString unfitWords(int count);
    static QString fullWords(); // "The disk is full: pinned songs are not being fetched."

signals:
    void changed(const QString &serverKey); // its pins, or which songs have a whole copy
    void said(const QString &serverKey, const QString &words);

private:
    struct Private;
    Private *d;
};

}
