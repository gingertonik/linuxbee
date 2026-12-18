#include "remote/guard.h"

namespace linuxbee::remote {

QString guardWords()
{
    return QStringLiteral(
        "Tracks on Navidrome cannot be changed here: their files are on the server.");
}

}
