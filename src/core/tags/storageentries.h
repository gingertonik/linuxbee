#pragma once
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <optional>

#include "tags/tagwriter.h"

// UN-RAW, W-PUTBACK-ENTRIES: the entries of a file that read into given keys, listed by name, and
// written back by name. Qt types only; the part that uses the tag library is storageentries_p.h.
// Contract: docs/spec/tag-undo.md (UN-RAW), docs/spec/tag-writing.md (W-PUTBACK-ENTRIES).
namespace linuxbee::tags {

// For each key, the entries that read into it (an upper-case key, as the reader names it).
using StorageEntries = QMap<QString, QList<StorageEntry>>;

// UN-RAW, what is kept: for each of `keys` that can be kept by name, the file's entries that read
// into it, none when it has none. A key is left out of the answer when an entry of it cannot be
// written back under its name (an ID3v2 frame of a kind this does not make, an MPEG-4 item that
// does not come back as it was read): the caller writes that key by its values, as before.
// Nothing at all when the file is of a kind not covered (Speex, Ogg FLAC, an APEv2 or ID3v1 tag
// inside an MP3, an unreadable file): Undo writes values there.
std::optional<StorageEntries> readStorageEntries(const QString &path, const QStringList &keys);

// W-UNCHANGED, UN-RAW 4: whether the entries `have` (as read for the same keys) are those `wanted`
// names. The order of entries is not compared; a key `have` lacks is a difference.
bool sameStorageEntries(const StorageEntries &have, const StorageEntries &wanted);

}
