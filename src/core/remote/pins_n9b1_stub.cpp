#include "remote/pins.h"

// N-9b1 stub: the builder writes pins.cpp and deletes this file.
namespace linuxbee::remote {

struct Pins::Private { };

Pins::Pins(const QString &, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
}

Pins::~Pins()
{
    delete d;
}

void Pins::setServers(const QList<Server> &)
{
}
void Pins::setCapBytes(qint64)
{
}
void Pins::setDriveRoom(std::function<qint64(const QString &)>, qint64)
{
}
void Pins::setTimeoutMs(int)
{
}
void Pins::setRetryMs(int)
{
}

bool Pins::pin(const QString &, Kind, const QString &, QString *)
{
    return false;
}

void Pins::unpin(const QString &, Kind, const QString &)
{
}

QList<Pins::Pinned> Pins::pins(const QString &) const
{
    return { };
}

QString Pins::localCopy(const QString &) const
{
    return { };
}

qint64 Pins::bytesHeld(const QString &) const
{
    return 0;
}

void Pins::catalogueSynced(const QString &, const SyncReport &)
{
}

QString Pins::capWords(qint64, qint64, qint64)
{
    return { };
}

QString Pins::driveWords(qint64, qint64)
{
    return { };
}

QString Pins::goneWords(int)
{
    return { };
}

QString Pins::unfitWords(int)
{
    return { };
}

QString Pins::fullWords()
{
    return { };
}

}
