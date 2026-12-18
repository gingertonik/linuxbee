#pragma once
#include <QString>

#include "remote/servers.h"

// RM-KEYS: the window's key store, the system keyring through QtKeychain (KWallet on KDE, the
// Secret Service elsewhere). Each call runs its QtKeychain job to its end with a local event loop.
// The keys are kept under the service name `linuxBee`, and nowhere else.
namespace linuxbee::ui {

class KeychainStore : public remote::KeyStore {
public:
    KeychainStore();
    QString unavailableReason() const override;
    bool write(const QString &entry, const QString &secret, QString *error) override;
    std::optional<QString> read(const QString &entry, QString *error) const override;
    bool remove(const QString &entry, QString *error) override;
};

}
