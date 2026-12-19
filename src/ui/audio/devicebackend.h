// LOCKED INTERFACE. Written by the reviewer, not the builder.
// PS-MAIN (docs/spec/playback-shell.md), AT-OWN (docs/spec/audio-thread.md): the program's real
// sound as one thing that can be made on the audio thread.
#pragma once

namespace linuxbee {
class AudioBackend;
class RemoteSource;
}

namespace linuxbee::ui {

// A new FfmpegAudioBackend over a new DeviceSink. The sink is the backend's child, so it goes
// with it. Both belong to the thread that calls this; call it on the thread they are to live
// on (it is a ThreadedAudioBackend::Factory). The caller owns what is returned.
linuxbee::AudioBackend *makeDeviceBackend();
// RM-PLAY (N-5b): the same, its engine given `source` for remote paths (not owned; it must outlive
// what is made, RemoteSource's lifetime). The window's backend is made with this one, so main.cpp
// uses the device maker and names neither the sink nor the engine (PS-MAIN, AT-OWN). A name of its
// own, not an overload: an overload would make `makeDeviceBackend` ambiguous where it is passed as
// a Factory.
linuxbee::AudioBackend *makeDeviceBackendWith(linuxbee::RemoteSource *source);

}
