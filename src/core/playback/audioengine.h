#pragma once
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

#include "playback/player.h"
#include "playback/remotesource.h"
#include "tags/tagreader.h"

// Plays a file: ffmpeg decodes it to plain samples in a child process, and
// the samples go to a sink a little at a time. Contract:
// docs/spec/audio-engine.md (AE-x). The sink is where sound leaves the
// program; the tests use one that only counts.
namespace linuxbee {

// Samples are 32-bit floats in the machine's byte order, channels interleaved.
struct PcmFormat {
    int sampleRate = 44100;
    int channels = 2;
    int bytesPerFrame() const { return channels * 4; }
    bool operator==(const PcmFormat &) const = default;
};

class PcmSink {
public:
    virtual ~PcmSink() = default;
    virtual bool start(const PcmFormat &format) = 0; // false: cannot play this format
    virtual void stop() = 0; // drops whatever is still buffered
    virtual void setPaused(bool paused) = 0;
    virtual qint64 bytesFree() const = 0; // how much write() would take now
    virtual qint64 write(const char *data, qint64 bytes) = 0; // returns what it took
    virtual bool idle() const = 0; // everything written has been heard
    // AE-QUEUED (G-1b): how much of what was written the sink still holds unplayed, in whole
    // frames. A sink that does not say holds nothing.
    virtual qint64 queuedBytes() const { return 0; }
    // AE-LOST (G-1c): the session failed (its device went away, or it stalled). A sink that does
    // not say never fails.
    virtual bool failed() const { return false; }
    // AE-MOVED (G-1c): the system plays to another device than this session's.
    virtual bool moved() const { return false; }
};

// AE-FORMAT
PcmFormat playbackFormat(const AudioInfo &info);

// AE-ARGS: the arguments ffmpeg is run with (the program name is not included).
QStringList decodeArguments(const QString &path, qint64 startMs, const PcmFormat &format);

class FfmpegAudioBackend : public AudioBackend {
    Q_OBJECT
public:
    // AE-READER (G-1L): how the engine reads a file's tags (readTags by default). For tests: a
    // reader that stalls stands in for a dead mount. Called on the engine's thread for the file
    // loaded, and on a thread of its own for the next file, so it must be safe to call from any
    // thread.
    using TagReader = std::function<ReadResult(const QString &path)>;
    void setTagReader(TagReader reader);
    // RM-PLAY (N-5b): where a remote path's bytes and tags come from. Not owned; it must outlive
    // the backend. With none, a remote path fails (RM-READ).
    void setRemoteSource(RemoteSource *source);
    bool playsRemote() const override; // true once a source is set

    // The sink is not owned and must outlive the backend.
    explicit FfmpegAudioBackend(PcmSink *sink, QObject *parent = nullptr,
        const QString &ffmpegProgram = QStringLiteral("ffmpeg"));
    ~FfmpegAudioBackend() override;

    void load(const QString &path) override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(qint64 ms) override;
    void setVolume(double linear) override;
    // AE-NEXT, AE-VOLUME (G-1): the file to follow, and each file's own gain.
    void setNext(const QString &path, double gain, quint64 token) override;
    void clearNext() override;
    void setGain(double gain) override;
    void setNextGain(double gain) override;

private:
    struct Private;
    Private *d;
};

}
