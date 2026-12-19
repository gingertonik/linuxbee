#include "playback/audioengine.h"

// N-5b stub: the builder defines these in audioengine.cpp and deletes this file.
namespace linuxbee {

void FfmpegAudioBackend::setRemoteSource(RemoteSource *)
{
}

bool FfmpegAudioBackend::playsRemote() const
{
    return false;
}

}
