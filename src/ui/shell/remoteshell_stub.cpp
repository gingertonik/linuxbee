#include "shell/remoteshell.h"

// N-4 stub: the builder replaces this file (RM-NODES, RM-WINDOW).
namespace linuxbee::ui {

struct RemoteShell::Private { };

RemoteShell::RemoteShell(
    LibraryShell *, QSettings *, remote::KeyStore *, const QString &, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
}

RemoteShell::~RemoteShell() = default;

void RemoteShell::syncAll()
{
}

QString RemoteShell::lastMessage() const
{
    return { };
}

int RemoteShell::catalogueReads() const
{
    return 0;
}

void RemoteShell::setTimeoutMs(int)
{
}

}
