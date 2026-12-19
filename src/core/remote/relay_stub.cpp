#include "remote/relay.h"

// N-5a stub: the builder writes relay.cpp in its place and deletes this file.
namespace linuxbee::remote {

struct Relay::Private { };

Relay::Relay(QObject *parent)
    : QObject(parent)
    , d(new Private)
{
}

Relay::~Relay()
{
    delete d;
}

bool Relay::listen(QString *error)
{
    if (error)
        *error = QStringLiteral("N-5a stub");
    return false;
}

quint16 Relay::port() const
{
    return 0;
}

QString Relay::open(const Server &, const QString &)
{
    return { };
}

void Relay::release(const QString &)
{
}

Relay::State Relay::state(const QString &) const
{
    return State::Unknown;
}

QString Relay::failure(const QString &) const
{
    return { };
}

void Relay::prefetch(const Server &, const QString &)
{
}

void Relay::setResumeMs(int)
{
}

}
