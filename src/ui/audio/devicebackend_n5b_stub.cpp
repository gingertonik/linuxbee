#include "audio/devicebackend.h"

// N-5b stub: the builder defines this in devicebackend.cpp and deletes this file.
namespace linuxbee::ui {

linuxbee::AudioBackend *makeDeviceBackendWith(linuxbee::RemoteSource *)
{
    return makeDeviceBackend();
}

}
