#include "remote/plays.h"

// N-7c stub: the builder writes these in plays.cpp and deletes this file.
namespace linuxbee::remote {

int Plays::refusedCount(const QString &) const
{
    return 0;
}

QString Plays::notTakenWords(int)
{
    return { };
}

}
