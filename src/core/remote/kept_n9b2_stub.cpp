#include "remote/guard.h"
#include "remote/relaysource.h"

// N-9b2 stub: the builder writes these where they belong and deletes this file.
namespace linuxbee::remote {

bool isKeptCopy(const QString &)
{
    return false;
}

void RelaySource::setLocalCopies(LocalCopy)
{
}

}
