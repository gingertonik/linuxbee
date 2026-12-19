#pragma once
#include <QList>
#include <QString>

#include <functional>
#include <optional>

#include "library/library.h"
#include "playback/remotesource.h"
#include "remote/relay.h"
#include "remote/remote.h"

// LOCKED (N-5b). The engine's RemoteSource over the relay (RM-RELAY) and the catalogues (RM-STORE).
// Contract: docs/spec/remote.md (RM-PLAY).
namespace linuxbee::remote {

class RelaySource : public RemoteSource {
public:
    // A song of a server's catalogue; nullopt when there is none. Called from any thread (the
    // window's is readCatalogueTrack, RM-PLAY).
    using TrackFor = std::function<std::optional<LibraryTrack>(
        const QString &serverKey, const QString &songId)>;

    // The relay is not owned and must outlive this source; it must be listening.
    RelaySource(Relay *relay, TrackFor tracks);
    ~RelaySource() override;

    // RM-PLAY: the servers this source plays from, each with its API key, as one snapshot. Set on
    // the owner's thread (the window's: where the settings and the key store are read) at start and
    // whenever the list changes; read under a lock from any thread. A key not in it is a server
    // that cannot be reached.
    void setServers(const QList<Server> &servers);

    QString open(const QString &path, QString *error) override;
    QString failure(const QString &opened) const override;
    void release(const QString &opened) override;
    void prefetch(const QString &path) override;
    ReadResult tags(const QString &path) const override;

private:
    struct Private;
    Private *d;
};

}
