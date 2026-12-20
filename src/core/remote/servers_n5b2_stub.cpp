#include "remote/servers.h"

// N-5b round 2 stub: the builder defines this in servers.cpp (and tells it from add and remove),
// and deletes this file.
namespace linuxbee::remote {

ServerListChanges *serverListChanges()
{
    static ServerListChanges one;
    return &one;
}

}
