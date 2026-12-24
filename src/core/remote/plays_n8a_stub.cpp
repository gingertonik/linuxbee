#include "remote/plays.h"

// N-8a stub: the builder defines these in plays.cpp and deletes this file.
namespace linuxbee::remote {

bool Plays::replacePlaylist(
    const QString &, const QString &, const QString &, const QStringList &, QString *)
{
    return false;
}

bool Plays::deletePlaylist(const QString &, const QString &, QString *)
{
    return false;
}

bool Plays::copyToServer(
    const QString &, const QString &, const QList<LibraryTrack> &, int *, QString *)
{
    return false;
}

QList<Plays::KeptList> Plays::keptLists(const QString &) const
{
    return { };
}

QString Plays::keptListName(const QString &)
{
    return { };
}

}
