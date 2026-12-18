#include "remote/servers.h"

// N-4 stub: the builder defines ServerList::setState in servers.cpp and deletes this file.
namespace linuxbee::remote {

QString ServerList::setState(const QString &, ServerEntry::State)
{
    return QStringLiteral("N-4 stub");
}

}
