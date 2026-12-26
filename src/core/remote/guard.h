#pragma once
#include <QString>

// RM-GUARD (docs/spec/remote.md): the one place the guard's words live. Every entry point that
// could change a file or its tags asks remote::isRemote(path) first, before the path is looked at
// in any other way, and answers with these words.
namespace linuxbee::remote {

// "Tracks on Navidrome cannot be changed here: their files are on the server."
QString guardWords();

// RM-KEPT (N-9b2): true for a path in a folder of kept copies, and for that folder: `kept/<64
// lowercase hex digits>/files` (RM-PIN, where), wherever it is, whether or not its kept.db is
// there. Such a file is linuxBee's own copy of a server's song, never a file of the library:
// remote::claimsRemote is true for it too.
bool isKeptCopy(const QString &path);

}
