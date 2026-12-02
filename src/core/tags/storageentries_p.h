#pragma once
// The part of storageentries.h that names tag library types: used by the writer.
#include <QSet>

#include <id3v2frame.h>
#include <id3v2tag.h>
#include <tbytevector.h>
#include <tpropertymap.h>
#include <tstring.h>
#include <tstringlist.h>

#include "tags/storageentries.h"

namespace TagLib {
class File;
}

namespace linuxbee::tags {

// W-ONLY: Frame::asProperties is protected in the tag library. Naming it through a derived
// struct lets a pointer to member reach it on any frame, and the call still goes to the
// frame's own override: these are the keys the tag library reads that frame as.
struct FrameProperties : TagLib::ID3v2::Frame {
    static TagLib::PropertyMap of(const TagLib::ID3v2::Frame *frame)
    {
        return (frame->*(&FrameProperties::asProperties))();
    }
};

// The tag library's String has an upper() and no lower(). Roles are written in small letters,
// as the files that are read hold them.
TagLib::String lowerOf(const TagLib::String &text);

// W-ONLY, lists of people: TIPL holds the keys of involvedPeopleMap(), TMCL the keys that begin
// PERFORMER:, each as a pair of a role and a name. False for any other key.
bool listOfPeopleFor(const TagLib::String &key, TagLib::ByteVector &frameId, TagLib::String &role);

// W-ONLY, lists of people: the pairs of the named role (compared ignoring case) are taken out
// of the list's frame and the new ones appended; every other pair stays, in its order. A list
// left with no pair is removed, and a missing list is made.
void rewriteListOfPeople(TagLib::ID3v2::Tag *tag, const TagLib::ByteVector &frameId,
    const TagLib::String &role, const TagLib::StringList &values);

// Whether UN-RAW covers this file: entries are kept and written back by name for the tags the
// reader shows, and no other tag of the file could stand in for them.
bool storageEntriesCover(TagLib::File *file);

// readStorageEntries on a file that is open.
std::optional<StorageEntries> readStorageEntries(TagLib::File *file, const QStringList &keys);

// W-PUTBACK-ENTRIES: for each key of `entries`, takes out every entry of the file that reads into
// it (an MPEG-4 raw item stays) and writes the entries given, under their names. False when one
// cannot be held under its name, or would take the place of a raw item. The file is not saved.
bool putStorageEntries(TagLib::File *file, const StorageEntries &entries);

}
