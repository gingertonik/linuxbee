#pragma once
#include <QObject>
#include <QString>

#include "remote/remote.h"

// LOCKED (N-5a). The loopback relay: what ffmpeg is given for a remote track instead of the
// server's address, so that the API key is in no process's arguments. Contract: docs/spec/remote.md
// (RM-RELAY, RM-RESUME, RM-PREFETCH). Design: design-14 §3.1 to §3.3 (the plan bundle).
namespace linuxbee::remote {

class Relay : public QObject {
    Q_OBJECT
public:
    explicit Relay(QObject *parent = nullptr);
    ~Relay() override;

    // RM-RELAY: listens on 127.0.0.1 only, on a port the system picks. False, with words, when it
    // cannot.
    bool listen(QString *error = nullptr);
    quint16 port() const; // 0 when not listening

    // RM-RELAY: an address for one song of one server, `http://127.0.0.1:<port>/<32 lowercase
    // hex>`, served until it is released. Empty when the relay is not listening, or the server is
    // one the client may not reach (RM-ONLY, RM-HTTP), or the song id is empty. Asks the server
    // nothing.
    QString open(const Server &server, const QString &songId);
    // The address is no longer served; a transfer under way is ended.
    void release(const QString &address);

    enum class State {
        Unknown, // not an address this relay handed out, or one released
        Open, // handed out; nothing has failed
        Failed, // the server could not give the song (RM-RESUME, RM-RELAY's refusals)
    };
    State state(const QString &address) const;
    // The words for a failed address; empty otherwise.
    QString failure(const QString &address) const;
    // RM-RELAY (N-5b): true once this server refused the key (RM-AUTH): the relay asks it nothing
    // more.
    bool refused(const Server &server) const;

    // RM-PREFETCH: the first 1 MiB of a song, asked for now and held, so that an address opened
    // later for it starts at once. At most two songs are held; a third pushes out the oldest.
    void prefetch(const Server &server, const QString &songId);

    // RM-RESUME, for tests: how long after a break the server is asked again before the address
    // fails (15,000 ms unless set).
    void setResumeMs(int ms);

private:
    struct Private;
    Private *d;
};

}
