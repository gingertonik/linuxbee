#include "remote/relaysource.h"

#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>

#include <utility>

// RM-PLAY (docs/spec/remote.md): the engine's RemoteSource over the relay and the catalogues. The
// API key is in the snapshot of servers and in the relay's own POST to the server, and nowhere
// this file hands out: what `open` gives is a relay address, never the server's.
namespace linuxbee::remote {

namespace {

QString unreachedWords()
{
    return QStringLiteral("The server could not be reached.");
}

QString refusedWords()
{
    return QStringLiteral("Navidrome refused the key.");
}

}

// Which thread touches which member: `relay` and `tracks` are set in the constructor and never
// changed; `copies` is set once, before the source is given to a backend (RM-KEPT). `servers` is
// written by the owner's thread (setServers) and read by any thread, both only while holding
// `lock`. Nothing here is held across a call into the relay or the catalogue.
struct RelaySource::Private {
    Relay *relay = nullptr;
    TrackFor tracks;
    LocalCopy copies;
    mutable QMutex lock;
    QList<Server> servers;

    // RM-KEPT: the song's whole copy, asked for afresh each time; empty unless the answer is the
    // absolute path of a file that is there.
    QString copyOf(const QString &path) const
    {
        if (!copies)
            return { };
        const QString copy = copies(path);
        const QFileInfo file(copy);
        return !copy.isEmpty() && file.isAbsolute() && file.isFile() ? copy : QString();
    }

    // The snapshot's server for a key, a copy, so the lock is not held while it is used.
    bool serverFor(const QString &key, Server *out) const
    {
        QMutexLocker locker(&lock);
        for (const Server &server : servers) {
            if (server.key == key) {
                *out = server;
                return true;
            }
        }
        return false;
    }
};

RelaySource::RelaySource(Relay *relay, TrackFor tracks)
    : d(new Private)
{
    d->relay = relay;
    d->tracks = std::move(tracks);
}

RelaySource::~RelaySource()
{
    delete d;
}

void RelaySource::setServers(const QList<Server> &servers)
{
    QMutexLocker locker(&d->lock);
    d->servers = servers;
}

void RelaySource::setLocalCopies(LocalCopy copies)
{
    d->copies = std::move(copies);
}

QString RelaySource::open(const QString &path, QString *error)
{
    auto fail = [error](const QString &words) {
        if (error)
            *error = words;
        return QString();
    };
    const auto parsed = parseSongUri(path);
    if (!parsed)
        return fail(unreachedWords());
    // RM-KEPT: before the servers and a refused key, so a kept song plays without them
    const QString copy = d->copyOf(path);
    if (!copy.isEmpty())
        return copy;
    Server server;
    if (!d->serverFor(parsed->first, &server))
        return fail(unreachedWords());
    if (d->relay->refused(server)) // RM-AUTH: the server is asked nothing more
        return fail(refusedWords());
    const QString address = d->relay->open(server, parsed->second);
    if (address.isEmpty())
        return fail(unreachedWords());
    return address;
}

QString RelaySource::failure(const QString &opened) const
{
    const QString words = d->relay->failure(opened);
    if (!words.isEmpty())
        return words;
    // A failed address always has words; should one ever have none, it is still a failure.
    return d->relay->state(opened) == Relay::State::Failed ? unreachedWords() : QString();
}

void RelaySource::release(const QString &opened)
{
    d->relay->release(opened);
}

void RelaySource::prefetch(const QString &path)
{
    const auto parsed = parseSongUri(path);
    Server server;
    if (!parsed || !d->copyOf(path).isEmpty() || !d->serverFor(parsed->first, &server))
        return;
    d->relay->prefetch(server, parsed->second); // the relay asks nothing of a refusing server
}

ReadResult RelaySource::tags(const QString &path) const
{
    const auto parsed = parseSongUri(path);
    if (!parsed || !d->tracks)
        return { };
    const std::optional<LibraryTrack> track = d->tracks(parsed->first, parsed->second);
    if (!track)
        return { };
    ReadResult result;
    result.status = ReadResult::Status::Ok;
    result.tags = track->tags;
    return result;
}

}
