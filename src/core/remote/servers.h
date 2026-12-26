#pragma once
#include <QMap>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QUrl>

#include <optional>

#include "remote/remote.h"

// The servers linuxBee knows and their keys. Contract: docs/spec/remote.md (RM-KEYS, RM-SAVE,
// RM-CHECK).
namespace linuxbee::remote {

// RM-KEYS: where API keys are kept. The window's is the system keyring (QtKeychain); tests give
// MemoryKeyStore. No implementation ever writes a key to a file of linuxBee's own.
class KeyStore {
public:
    virtual ~KeyStore() = default;
    virtual QString unavailableReason() const = 0; // empty when keys can be kept
    virtual bool write(const QString &entry, const QString &secret, QString *error) = 0;
    virtual std::optional<QString> read(const QString &entry, QString *error) const = 0;
    virtual bool remove(const QString &entry, QString *error) = 0;
};

class MemoryKeyStore : public KeyStore {
public:
    QString unavailable; // set it to make the store refuse everything, with these words
    QMap<QString, QString> secrets;
    QString unavailableReason() const override { return unavailable; }
    bool write(const QString &entry, const QString &secret, QString *error) override
    {
        if (!unavailable.isEmpty()) {
            if (error)
                *error = unavailable;
            return false;
        }
        secrets.insert(entry, secret);
        return true;
    }
    std::optional<QString> read(const QString &entry, QString *error) const override
    {
        if (!unavailable.isEmpty() || !secrets.contains(entry)) {
            if (error)
                *error = unavailable.isEmpty() ? QStringLiteral("no such key") : unavailable;
            return std::nullopt;
        }
        return secrets.value(entry);
    }
    bool remove(const QString &entry, QString *) override
    {
        secrets.remove(entry);
        return true;
    }
};

struct ServerEntry {
    QString key; // linuxBee's own short name: "n1", "n2", ...
    QUrl address;
    QString keyringEntry; // the key store's name for its API key
    // RM-STATE (N-4): whether the server's key was ever taken. Kept in the settings; a server kept
    // before there was a state reads as NotChecked.
    enum class State { NotChecked, Checked, Refused };
    State state = State::NotChecked;
};

// RM-PLAY (N-5b round 2): told after a ServerList adds or removes a server, on the thread that did
// it, so that what plays from the list follows it at once (the window's source snapshot). One for
// the program.
class ServerListChanges : public QObject {
    Q_OBJECT
signals:
    void changed();
};
ServerListChanges *serverListChanges();

// RM-SAVE: the server list, kept in the settings (never with a key) and the key store.
class ServerList {
public:
    ServerList(QSettings *settings, KeyStore *keys);
    QList<ServerEntry> servers() const; // in the order added
    // Empty on success (and *added filled), otherwise why nothing was kept.
    QString add(const QUrl &address, const QString &apiKey, ServerEntry *added = nullptr);
    QString remove(const QString &serverKey); // empty on success
    // RM-STATE (N-4): empty on success; words for a server that is not in the list.
    QString setState(const QString &serverKey, ServerEntry::State state);
    std::optional<Server> server(
        const QString &serverKey, QString *error) const; // the key read back
    // RM-PIN (N-9b1 round 3): every server of the list, in the order added, for Pins::setServers:
    // one whose key cannot be read now (a locked keyring) has an empty one, and is not left out.
    QList<Server> everyServer() const;

private:
    QSettings *m_settings;
    KeyStore *m_keys;
};

// RM-CHECK: asks the server `ping` once. finished() comes from the event loop with `ok`, whether
// the key was refused, and words for the user.
class Check : public QObject {
    Q_OBJECT
public:
    explicit Check(const Server &server, QObject *parent = nullptr);
    ~Check() override;
    void setTimeoutMs(int ms);
    void start();
    // RM-CHECK round 2, once finished(): true only when no connection was made or no answer came in
    // time. An answer that is not Subsonic's (an HTTP 401, 429, 5xx ...) is not this.
    bool unreachable() const;

signals:
    void finished(bool ok, bool keyRefused, const QString &words);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}
