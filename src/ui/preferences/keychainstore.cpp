#include "preferences/keychainstore.h"

#include <QEventLoop>

#include <qt6keychain/keychain.h>

// Nothing here is written to a log or a message but the words QtKeychain gives for a failed job,
// which never hold the secret (RM-SECRET).
namespace linuxbee::ui {

namespace {

const QString serviceName = QStringLiteral("linuxBee");

// Runs the job to its end. The caller's page keeps its Add disabled meanwhile.
void runToEnd(QKeychain::Job &job)
{
    job.setAutoDelete(false);
    QEventLoop loop;
    QObject::connect(&job, &QKeychain::Job::finished, &loop, &QEventLoop::quit);
    job.start();
    loop.exec();
}

QString wordsOf(const QKeychain::Job &job)
{
    const QString text = job.errorString();
    return text.isEmpty() ? QStringLiteral("the keyring refused the request") : text;
}

}

KeychainStore::KeychainStore() = default;

QString KeychainStore::unavailableReason() const
{
    if (QKeychain::isAvailable())
        return { };
    return QStringLiteral(
        "no keyring is available (KWallet or a Secret Service must be running and unlocked)");
}

bool KeychainStore::write(const QString &entry, const QString &secret, QString *error)
{
    const QString unavailable = unavailableReason();
    if (!unavailable.isEmpty()) {
        if (error)
            *error = unavailable;
        return false;
    }
    QKeychain::WritePasswordJob job(serviceName);
    job.setKey(entry);
    job.setTextData(secret);
    runToEnd(job);
    if (job.error() != QKeychain::NoError) {
        if (error)
            *error = wordsOf(job);
        return false;
    }
    return true;
}

std::optional<QString> KeychainStore::read(const QString &entry, QString *error) const
{
    const QString unavailable = unavailableReason();
    if (!unavailable.isEmpty()) {
        if (error)
            *error = unavailable;
        return std::nullopt;
    }
    QKeychain::ReadPasswordJob job(serviceName);
    job.setKey(entry);
    runToEnd(job);
    if (job.error() != QKeychain::NoError) {
        if (error)
            *error = job.error() == QKeychain::EntryNotFound ? QStringLiteral("no such key")
                                                             : wordsOf(job);
        return std::nullopt;
    }
    return job.textData();
}

bool KeychainStore::remove(const QString &entry, QString *error)
{
    const QString unavailable = unavailableReason();
    if (!unavailable.isEmpty()) {
        if (error)
            *error = unavailable;
        return false;
    }
    QKeychain::DeletePasswordJob job(serviceName);
    job.setKey(entry);
    runToEnd(job);
    // A key that is not there is as good as removed.
    if (job.error() != QKeychain::NoError && job.error() != QKeychain::EntryNotFound) {
        if (error)
            *error = wordsOf(job);
        return false;
    }
    return true;
}

}
