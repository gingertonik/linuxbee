#include "remote/remote.h"

// N-1 stub: the builder replaces this file (RM-x). Nothing here talks to anything.
namespace linuxbee::remote {

QString songUri(const QString &, const QString &)
{
    return { };
}

bool isRemote(const QString &)
{
    return false;
}

std::optional<std::pair<QString, QString>> parseSongUri(const QString &)
{
    return std::nullopt;
}

bool httpAllowed(const QUrl &)
{
    return false;
}

struct Catalogue::Private { };

Catalogue::Catalogue()
    : d(std::make_unique<Private>())
{
}

Catalogue::~Catalogue() = default;

bool Catalogue::open(const QString &, const QString &, QString *error)
{
    if (error)
        *error = QStringLiteral("N-1 stub");
    return false;
}

int Catalogue::songCount() const
{
    return 0;
}

int Catalogue::albumCount() const
{
    return 0;
}

int Catalogue::playlistCount() const
{
    return 0;
}

QList<LibraryTrack> Catalogue::tracks() const
{
    return { };
}

std::optional<LibraryTrack> Catalogue::track(const QString &) const
{
    return std::nullopt;
}

QStringList Catalogue::playlistSongs(const QString &) const
{
    return { };
}

struct Sync::Private { };

Sync::Sync(const Server &, Catalogue *, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
}

Sync::~Sync() = default;

void Sync::setTimeoutMs(int)
{
}

void Sync::start()
{
    SyncReport report;
    report.refused = QStringLiteral("N-1 stub");
    QMetaObject::invokeMethod(
        this, [this, report] { emit finished(report); }, Qt::QueuedConnection);
}

bool Sync::refusedByServer() const
{
    return false;
}

}
