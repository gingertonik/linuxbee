#pragma once
#include <QString>

#include "tags/tagreader.h"

// LOCKED (N-5b). What the audio engine asks about a remote track (a path that claims remote,
// RM-URI), so that it plays one without knowing where the bytes come from. Contract:
// docs/spec/remote.md (RM-PLAY). Every call may come from any thread: the engine reads the next
// file's tags on a thread of its own. Lifetime: a source must outlive the backend it is given to
// and every tag read that backend started, including the next file's, on its detached thread. The
// window keeps its source until the program ends.
namespace linuxbee {

class RemoteSource {
public:
    virtual ~RemoteSource() = default;

    // RM-PLAY: what ffmpeg is to open for `path` (an address of the relay, never the server's).
    // Empty, with the words in *error, when it cannot be played now.
    virtual QString open(const QString &path, QString *error) = 0;
    // RM-PLAY: asked at every end of ffmpeg's output for what `open` gave: the words when that
    // address failed (a break past the resume time, a refusal), so that the end is a failure, not
    // the track's end. Empty when it did not fail.
    virtual QString failure(const QString &opened) const = 0;
    // What `open` gave is no longer needed.
    virtual void release(const QString &opened) = 0;
    // RM-PLAY, RM-PREFETCH: `path` is the next file (AE-NEXT); its head may be fetched now.
    virtual void prefetch(const QString &path) = 0;
    // AE-READER for a remote path: its tags and audio, from the catalogue, never the network.
    // NotFound for a song no catalogue holds.
    virtual ReadResult tags(const QString &path) const = 0;
};

}
