#include "remote/remote.h"

// N-3 round 2 stub: the builder defines claimsRemote in remote.cpp and deletes this file.
namespace linuxbee::remote {

bool claimsRemote(const QString &text)
{
    return isRemote(text);
}

}
