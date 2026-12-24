#include "remote/reach.h"

// N-9d stub: the builder writes reach.cpp and deletes this file.
namespace linuxbee::remote {

struct Reach::Private { };

Reach::Reach(QObject *parent)
    : QObject(parent)
    , d(new Private)
{
}

Reach::~Reach()
{
    delete d;
}

void Reach::setServers(const QList<Server> &)
{
}
void Reach::setEveryMs(int)
{
}
void Reach::setTimeoutMs(int)
{
}
void Reach::noAnswer(const QString &)
{
}
void Reach::answered(const QString &, bool)
{
}

bool Reach::notReached(const QString &) const
{
    return false;
}

}
