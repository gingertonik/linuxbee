#include "remote/plays.h"

// N-6 stub: the builder writes plays.cpp in its place and deletes this file.
namespace linuxbee::remote {

struct Plays::Private { };

Plays::Plays(const QString &, std::function<QDateTime()>, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
}

Plays::~Plays()
{
    delete d;
}

void Plays::setServers(const QList<Server> &)
{
}
void Plays::setTimeoutMs(int)
{
}
void Plays::setRetryMs(int)
{
}
void Plays::watch(Player *)
{
}
void Plays::sendWaiting()
{
}

QList<PendingPlay> Plays::waiting(const QString &) const
{
    return { };
}

int Plays::keptCount(const QString &) const
{
    return 0;
}

QString Plays::notSentWords(int)
{
    return { };
}

}
