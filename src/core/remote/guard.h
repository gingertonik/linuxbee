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
//
// (Round 2) By the text of the clean path alone: the drive is never looked at. Asked by all that
// only want to know: the player, the window, a playlist, a scan's known tracks.
bool isKeptCopy(const QString &path);

// (Round 2) For a tool about to write, move, remove or trash, and only to decide: the path worked
// on stays the one given. True when the path leads into a folder of kept copies, every link
// followed, a last one too. What is not there yet is judged by the deepest folder that is.
bool leadsToKeptCopy(const QString &path);

// (Round 2) The same for a name that is itself made, moved or removed: its folder is followed and
// the name is not. So a link to one copy, in a folder of the owner's, does not lie among them.
bool liesInKeptCopies(const QString &path);

}
