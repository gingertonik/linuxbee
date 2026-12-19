#include "remote/relaysource.h"

// N-5b stub: the builder writes relaysource.cpp in its place and deletes this file.
namespace linuxbee::remote {

struct RelaySource::Private { };

RelaySource::RelaySource(Relay *, TrackFor)
    : d(new Private)
{
}

RelaySource::~RelaySource()
{
    delete d;
}

void RelaySource::setServers(const QList<Server> &)
{
}

QString RelaySource::open(const QString &, QString *error)
{
    if (error)
        *error = QStringLiteral("N-5b stub");
    return { };
}

QString RelaySource::failure(const QString &) const
{
    return { };
}

void RelaySource::release(const QString &)
{
}

void RelaySource::prefetch(const QString &)
{
}

ReadResult RelaySource::tags(const QString &) const
{
    return { };
}

}
