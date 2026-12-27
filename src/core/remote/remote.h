#pragma once
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <memory>
#include <optional>
#include <utility>

#include "library/library.h"

// A remote library: a Navidrome (OpenSubsonic) server's catalogue, kept in a database of its own,
// and the sync that fills it. Contract: docs/spec/remote.md (RM-x). Design: design-14 (the plan
// bundle).
namespace linuxbee::remote {

// RM-URI: the path of a remote track. Local paths always start with '/', so the two never meet.
QString songUri(const QString &serverKey, const QString &songId);
bool isRemote(const QString &path);
// RM-GUARD (N-3 round 2): true when the text's scheme is `navidrome`, in any case, however
// percent-encoded, well-formed or not. Every guard asks this, not isRemote: what is not a
// well-formed track is still not a local path. isRemote is true only for a well-formed track
// (RM-URI).
bool claimsRemote(const QString &text);
std::optional<std::pair<QString, QString>> parseSongUri(const QString &uri); // server key, song id
// RM-PLAY (N-5b): one song of the catalogue at `databasePath` (RM-STORE), as RM-TRACK makes it,
// read on a connection of this call's own, opened read-only, so from any thread. It waits out a
// writer (a sync storing) for up to 2 s. nullopt when the file or the song is not there; the file
// is never made.
std::optional<LibraryTrack> readCatalogueTrack(
    const QString &databasePath, const QString &serverKey, const QString &songId);

// RM-HTTP: plain HTTP only to loopback and the tailnet; https anywhere.
bool httpAllowed(const QUrl &address);

// What is needed to reach one server. The key is held in memory only (RM-SECRET).
struct Server {
    QString key; // linuxBee's own short name for the server
    QUrl address; // e.g. http://host.tailnet.ts.net:4533
    QString apiKey; // nds_...
};

struct SyncReport {
    bool completed = false; // every page was read and stored
    int songs = 0, albums = 0, playlists = 0; // held after the sync
    int removed = 0; // songs removed, only by a completed sync
    int playlistsRemoved = 0; // (round 4) playlists removed, or emptied, by a completed sync
    // (round 4) the sync completed having read fewer songs than the server counts: nothing was
    // removed
    bool removalsHeld = false;
    QString refused; // why it did not complete, in words; empty when it did
    // RM-REACH (N-9d): it did not complete because a request got no answer: no connection, none in
    // time, or a gateway's 502, 503 or 504. Whatever `refused` says.
    bool noAnswer = false;
    // RM-HELD: it did not complete because another program held the catalogue as it was to be
    // stored: everything was read and nothing stored.
    bool notStored = false;
};

// RM-STORE: the catalogue of one server, in its own SQLite file.
class Catalogue {
public:
    Catalogue();
    ~Catalogue();
    Catalogue(const Catalogue &) = delete;
    Catalogue &operator=(const Catalogue &) = delete;

    // RM-HELD: with another program holding the file it waits a tenth of a second, and *error is
    // heldWords(). The reads and the store of an open one wait half a second. A file that needs no
    // upgrade is opened though another program writes to it.
    bool open(const QString &databasePath, const QString &serverKey, QString *error);
    // RM-HELD: whether a sync could store now; a short look, that waits a tenth of a second:
    // linuxBee's own reads on other threads are not another program.
    bool canWrite() const;
    static QString heldWords();
    // RM-HELD: what the last read, store or canWrite() met. What a read gave then is not "none".
    // Held: another program has the file. Lost: the file could not be read or written (its drive
    // went, it is damaged): this catalogue is closed until open() is called again.
    enum class Trouble { None, Held, Lost };
    Trouble trouble() const;
    static QString lostWords();
    static QString damagedWords(const QString &databasePath); // no database, or not a whole one
    int songCount() const;
    int albumCount() const;
    int playlistCount() const;
    QList<LibraryTrack> tracks() const; // RM-TRACK
    std::optional<LibraryTrack> track(const QString &songId) const;
    QStringList playlistSongs(const QString &playlistId) const; // in order, a song twice kept twice
    // RM-NODES (N-4): the playlists held, id and name, by name (case aside), then id.
    QList<std::pair<QString, QString>> playlists() const;

    struct Private;

private:
    std::unique_ptr<Private> d;
};

// RM-SYNC: one full pass of the server into the catalogue, off the caller's thread's work: start()
// returns at once and finished() comes from the event loop.
class Sync : public QObject {
    Q_OBJECT
public:
    Sync(const Server &server, Catalogue *catalogue, QObject *parent = nullptr);
    ~Sync() override;
    void setTimeoutMs(int ms); // RM-TIMEOUT: 10 s unless set
    void start();
    bool refusedByServer() const; // RM-AUTH: the key was refused; nothing more is asked

signals:
    void finished(const linuxbee::remote::SyncReport &report);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}
