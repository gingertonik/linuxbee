#include "remote/remote.h"

// HELD-START stub: write these in remote.cpp and delete this file.
namespace linuxbee::remote {

bool Catalogue::canWrite() const
{
    return true;
}

QString Catalogue::heldWords()
{
    return { };
}

Catalogue::Trouble Catalogue::trouble() const
{
    return Trouble::None;
}

QString Catalogue::lostWords()
{
    return { };
}

QString Catalogue::damagedWords(const QString &)
{
    return { };
}

}
