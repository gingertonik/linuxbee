#pragma once
#include <QString>

// RM-GUARD (docs/spec/remote.md): the one place the guard's words live. Every entry point that
// could change a file or its tags asks remote::isRemote(path) first, before the path is looked at
// in any other way, and answers with these words.
namespace linuxbee::remote {

// "Tracks on Navidrome cannot be changed here: their files are on the server."
QString guardWords();

}
