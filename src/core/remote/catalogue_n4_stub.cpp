#include "remote/remote.h"

// N-4 stub: the builder defines Catalogue::playlists in remote.cpp and deletes this file.
namespace linuxbee::remote {

QList<std::pair<QString, QString>> Catalogue::playlists() const
{
    return { };
}

}
