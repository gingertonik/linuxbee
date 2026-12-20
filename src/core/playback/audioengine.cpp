#include "playback/audioengine.h"

#include <QElapsedTimer>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QTimer>

#include <signal.h>
#include <sys/types.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <thread>

#include "remote/remote.h"

namespace linuxbee {

namespace {

// AE-POSITION: positionChanged comes at most once per 100 ms of music.
constexpr qint64 kPositionStepMs = 100;
// How often the engine moves decoded samples into the sink and looks at the decoder.
constexpr int kPumpIntervalMs = 10;
// AE-MEMORY: ffmpeg is held back while more than the high mark waits in the program,
// and let go again once less than the low mark is left.
constexpr qint64 kHighWaterBytes = 4 << 20;
constexpr qint64 kLowWaterBytes = 1 << 20;
// The end of ffmpeg's error output is kept for a failure message.
constexpr qsizetype kErrorTextLimit = 8192;
// AE-BOUND: a played-out file waits this long for the next one's first samples.
constexpr qint64 kJoinBoundMs = 500;
// AE-LOST: a lost session is started again at most this often, and for this long after the first
// try.
constexpr qint64 kLostTryMs = 100;
constexpr qint64 kLostBoundMs = 2000;

}

namespace {

// One file's decoder: the ffmpeg child, what it has given and what became of it. The engine holds
// the loaded file's decoder and, at most, the one of the file that follows it (AE-NEXT).
struct Decoder {
    QProcess process;
    QString path; // the file this decoder reads
    AudioInfo info; // its audio properties, from the tag reader
    double gain = 1.0; // AE-VOLUME: this file's own factor, beside the user's volume
    QByteArray pending; // decoded bytes the sink has not taken yet
    QByteArray errorOutput; // the end of what ffmpeg wrote to its error output
    bool done = false; // ffmpeg has exited
    bool failed = false; // ffmpeg exited with an error
    bool startFailed = false; // ffmpeg could not be started at all
    bool killing = false; // this engine is ending ffmpeg itself; its exit is no failure
    bool held = false; // AE-MEMORY: ffmpeg is stopped with SIGSTOP
    qint64 handedBytes = 0; // bytes given to the sink since the decode started
    RemoteSource *source = nullptr; // RM-PLAY: whose address `opened` is (a remote path only)
    QString opened; // RM-PLAY: the relay address this ffmpeg reads, until it is released
    QString failWords; // RM-PLAY: why the source says that address failed; empty if it did not
};

// AE-NEXT: the file that follows the loaded one. Its decoder exists from the call to setNext; its
// ffmpeg starts later (when the loaded file's has exited without an error).
struct NextFile {
    std::unique_ptr<Decoder> dec;
    quint64 token = 0;
    quint64 serial = 0; // names this setNext, so a late answer of the tag thread is known
    bool infoReady = false; // the tag thread has answered, and the file can be played
    bool started = false; // its ffmpeg has been started
    bool revoked = false; // AE-REVOKE: the join was taken back after it was made
};

// AE-NEXT: how the tag thread reaches the engine, if the engine is still there. The thread is
// never waited for (a dead mount must not hang the program), so it holds this, not the engine.
struct Mailbox {
    QMutex lock;
    QObject *target = nullptr;
};

}

struct FfmpegAudioBackend::Private {
    // AE-READER: how a file's tags are read; empty means readTags.
    FfmpegAudioBackend::TagReader tagReader;
    // RM-PLAY: where a remote path's bytes and tags come from; none means a remote path fails.
    // Set on the engine's thread, read there and (as a copy) by the next file's tag thread.
    RemoteSource *source = nullptr;

    Private(FfmpegAudioBackend *o, PcmSink *s, const QString &program)
        : owner(o)
        , sink(s)
        , ffmpegProgram(program)
        , mailbox(std::make_shared<Mailbox>())
    {
        mailbox->target = owner;
        timer.setInterval(kPumpIntervalMs);
        QObject::connect(&timer, &QTimer::timeout, owner, [this] { pump(); });
        cur = makeDecoder();
    }

    ~Private()
    {
        // The tag thread is not waited for: it finds the engine gone and lets go of the mailbox.
        QMutexLocker locker(&mailbox->lock);
        mailbox->target = nullptr;
    }

    std::unique_ptr<Decoder> makeDecoder()
    {
        auto d = std::make_unique<Decoder>();
        wire(*d);
        return d;
    }

    // Reports of one decoder's ffmpeg. `d` is looked at by address, so the decoder that has
    // become the loaded one keeps its connections.
    void wire(Decoder &d)
    {
        Decoder *dp = &d;
        QObject::connect(&d.process, &QProcess::readyReadStandardError, owner,
            [this, dp] { appendErrorOutput(*dp); });
        QObject::connect(&d.process, &QProcess::finished, owner,
            [this, dp](int code, QProcess::ExitStatus status) {
                dp->done = true;
                appendErrorOutput(*dp);
                if (!dp->killing && (status != QProcess::NormalExit || code != 0))
                    dp->failed = true;
                if (!dp->killing)
                    remoteEnded(*dp);
            });
        // Can be raised while play() is still running, so it only schedules the report.
        QObject::connect(
            &d.process, &QProcess::errorOccurred, owner, [this, dp](QProcess::ProcessError error) {
                if (dp->killing || error != QProcess::FailedToStart)
                    return;
                if (dp == cur.get())
                    failLater(QStringLiteral("ffmpeg was not found."));
                else
                    dp->startFailed = true; // the next file is dropped, without a report
            });
    }

    FfmpegAudioBackend *owner;
    PcmSink *sink;
    QString ffmpegProgram;
    std::shared_ptr<Mailbox> mailbox;
    QTimer timer;
    std::unique_ptr<Decoder> cur; // the file loaded
    std::unique_ptr<NextFile> next; // AE-NEXT: the file that follows it, if one was named
    quint64 nextSerial = 0; // counts calls of setNext that start a read of tags
    QElapsedTimer boundClock; // AE-BOUND: since the loaded file was played out
    bool boundRunning = false;

    QString openError; // AE-FAIL: why the file cannot be played, empty when it can
    bool loaded = false; // a file is loaded and not yet ended, failed or stopped
    bool playing = false; // the sink is started and ffmpeg feeds it
    bool paused = false; // playing, but the sink has been told to pause
    bool retrying = false; // AE-LOST: a lost session is being started again, and none runs now
    QElapsedTimer retryClock; // AE-LOST: since the first try (or since play, after a pause)
    QElapsedTimer retryLast; // AE-LOST: since the last try
    double volume = 1.0; // AE-VOLUME: applied to samples as they are handed over
    PcmFormat format;
    qint64 startMs = 0; // where the current decode started
    qint64 reportedMs = -1; // last positionChanged value; -1 after a load or seek
    int generation = 0; // counts loads, stops and failures; late callbacks check it

    // AE-POSITION: where playback started, plus what the sink has played of the loaded file:
    // its handed bytes, less what the sink still holds of it. Between a join and the moment it is
    // heard (AE-HEARD) the sink also holds the head of the next file, which is not the loaded
    // file's.
    qint64 positionMs() const
    {
        const qint64 bytesPerFrame = format.bytesPerFrame();
        const qint64 held = std::max<qint64>(0, sink->queuedBytes() - nextHanded());
        const qint64 played = std::clamp<qint64>(cur->handedBytes - held, 0, cur->handedBytes);
        return startMs + (played / bytesPerFrame) * 1000 / format.sampleRate;
    }

    // What of the next file has been given to the sink: a join is made when this is above 0.
    qint64 nextHanded() const { return next && next->dec ? next->dec->handedBytes : 0; }

    // AE-POSITION: reported at most once per 100 ms of music, and only once something was handed.
    void reportPosition()
    {
        if (cur->handedBytes <= 0)
            return;
        const qint64 ms = positionMs();
        if (reportedMs < 0 || ms - reportedMs >= kPositionStepMs) {
            reportedMs = ms;
            emit owner->positionChanged(ms);
        }
    }

    // A pid of 0 or less would reach a whole process group, so it is never signalled.
    static void signalDecoder(Decoder &d, int signal)
    {
        const qint64 pid = d.process.processId();
        if (pid > 0)
            ::kill(static_cast<pid_t>(pid), signal);
    }

    static void appendErrorOutput(Decoder &d)
    {
        d.errorOutput += d.process.readAllStandardError();
        if (d.errorOutput.size() > kErrorTextLimit)
            d.errorOutput.remove(0, d.errorOutput.size() - kErrorTextLimit);
    }

    // RM-PLAY: the words of a remote path with no source to play it from (RM-READ's).
    static QString noSourceWords()
    {
        return QStringLiteral("Navidrome songs cannot be played yet.");
    }

    // RM-PLAY: what a decoder's address is no longer needed for. Given back once.
    static void releaseOpened(Decoder &d)
    {
        if (d.source && !d.opened.isEmpty())
            d.source->release(d.opened);
        d.opened.clear();
    }

    // RM-PLAY: ffmpeg's output has ended. The source is asked whether that address failed, whatever
    // ffmpeg's own exit said (a cut answer can end as a whole file), and the address is released.
    static void remoteEnded(Decoder &d)
    {
        if (!d.source || d.opened.isEmpty())
            return;
        const QString words = d.source->failure(d.opened);
        if (!words.isEmpty()) {
            d.failed = true;
            d.failWords = words;
        }
        releaseOpened(d);
    }

    // RM-PLAY: starts a decoder's ffmpeg at `fromMs`. A remote path is given to ffmpeg as a fresh
    // address of the source (never the path, never the server's address), asked for at every start.
    // Empty when ffmpeg was started (its own failure to start is reported as before); otherwise the
    // words for why it cannot be, and nothing was started.
    QString startDecoder(Decoder &d, qint64 fromMs)
    {
        QString target = d.path;
        if (remote::claimsRemote(d.path)) {
            if (!source)
                return noSourceWords();
            QString error;
            target = source->open(d.path, &error);
            if (target.isEmpty())
                return error.isEmpty() ? QStringLiteral("The server could not be reached.") : error;
            d.source = source;
            d.opened = target;
            d.failWords.clear();
        }
        d.process.start(ffmpegProgram, decodeArguments(target, fromMs, format));
        return { };
    }

    // AE-FAIL: the last line ffmpeg wrote, or the default when it wrote none. A remote address that
    // failed says why in the source's words (RM-PLAY).
    QString decodeFailureMessage() const
    {
        if (!cur->failWords.isEmpty())
            return cur->failWords;
        const QStringList lines = QString::fromUtf8(cur->errorOutput).split(QLatin1Char('\n'));
        for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
            const QString line = it->trimmed();
            if (!line.isEmpty())
                return line;
        }
        return QStringLiteral("The file cannot be played.");
    }

    // Ends ffmpeg and drops what it had written. Emits nothing.
    static void stopDecoder(Decoder &d)
    {
        if (d.process.state() != QProcess::NotRunning) {
            d.killing = true;
            if (d.held)
                signalDecoder(d, SIGCONT); // a held child is resumed before it is killed
            d.process.kill();
            d.process.waitForFinished(1000); // the one short wait: a child being killed
            d.killing = false;
        }
        d.held = false;
        // Whatever it wrote before it died. A decoder that never started is not open, and reading
        // it prints a Qt warning.
        if (d.process.isOpen()) {
            d.process.readAll();
            d.process.readAllStandardError();
        }
        releaseOpened(d); // RM-PLAY: its address is no longer needed
        d.failWords.clear();
        d.errorOutput.clear();
        d.done = false;
        d.failed = false;
        d.startFailed = false;
    }

    // AE-NEXT: forgets the next file, ending its ffmpeg. A late answer of the tag thread for it
    // is ignored (its serial no longer matches). Emits nothing.
    void forgetNext()
    {
        if (next && next->dec)
            stopDecoder(*next->dec);
        next.reset();
        ++nextSerial;
        // AE-BOUND: the wait for a late next file runs once; forgetting the next file does not
        // start it again (stop, load, seek, play and join do, where they clear boundRunning).
    }

    // AE-SEEK: the next file begins again from its first sample: its ffmpeg is ended and made
    // ready to start again, and what was handed of it is forgotten (the sink restart drops it).
    void restartNext()
    {
        if (!next)
            return;
        if (next->revoked) { // AE-SEEK: a seek after a join was taken back drops the next file
            forgetNext();
            return;
        }
        std::unique_ptr<Decoder> fresh = makeDecoder();
        fresh->path = next->dec->path;
        fresh->info = next->dec->info;
        fresh->gain = next->dec->gain;
        stopDecoder(*next->dec);
        next->dec = std::move(fresh);
        next->started = false;
        boundRunning = false;
    }

    // Stops everything at once and forgets the file. Emits nothing.
    void halt()
    {
        ++generation;
        timer.stop();
        stopDecoder(*cur);
        forgetNext();
        if (playing)
            sink->stop();
        playing = false;
        paused = false;
        retrying = false; // AE-LOST: the tries end with the playing
        loaded = false;
        cur->pending.clear();
    }

    // AE-FAIL, AE-ASYNC: the failure is reported from the event loop, and only if nothing
    // has been loaded or stopped in the meantime. The file is not played again.
    void failLater(const QString &message)
    {
        timer.stop();
        loaded = false;
        const int gen = generation;
        QTimer::singleShot(0, owner, [this, gen, message] {
            if (generation != gen)
                return;
            halt();
            emit owner->failed(message);
        });
    }

    // AE-MEMORY: hold ffmpeg back while the program has more than a few megabytes of
    // its output waiting; let it run again once the sink has drawn most of it away.
    // Runs while paused too, so a paused engine does not grow either. Each decoder is
    // held on its own account.
    static void throttleDecoder(Decoder &d)
    {
        if (d.process.state() != QProcess::Running)
            return;
        const qint64 waiting = d.process.bytesAvailable();
        if (!d.held && waiting > kHighWaterBytes) {
            signalDecoder(d, SIGSTOP);
            d.held = true;
        } else if (d.held && waiting < kLowWaterBytes) {
            signalDecoder(d, SIGCONT);
            d.held = false;
        }
    }

    // AE-FORMAT: the file's own format, else 48000 Hz stereo, which ffmpeg is asked to resample to.
    bool startSink(PcmFormat preferred)
    {
        format = preferred;
        if (sink->start(format))
            return true;
        format = PcmFormat { 48000, 2 };
        return sink->start(format);
    }

    // AE-VOLUME: the samples handed over are scaled on the way out, by the volume times the
    // file's own gain, held between 0 and 1. What the sink does not take stays unscaled in
    // pending, so it is scaled once, at the volume in force when it is handed over.
    qint64 writeToSink(Decoder &d, qint64 bytes)
    {
        const double factor = std::clamp(volume * d.gain, 0.0, 1.0);
        if (factor >= 1.0)
            return sink->write(d.pending.constData(), bytes);
        QByteArray scaled(d.pending.constData(), bytes);
        for (qint64 i = 0; i + 4 <= bytes; i += 4) {
            float v = 0;
            std::memcpy(&v, scaled.constData() + i, 4);
            v *= static_cast<float>(factor);
            std::memcpy(scaled.data() + i, &v, 4);
        }
        return sink->write(scaled.constData(), bytes);
    }

    // Moves what the sink has room for from a decoder to the sink.
    void handOver(Decoder &d)
    {
        const qint64 bytesPerFrame = format.bytesPerFrame();
        qint64 room = sink->bytesFree();
        room -= room % bytesPerFrame;
        if (room > 0 && d.pending.size() < room)
            d.pending += d.process.read(room - d.pending.size());
        // Only whole frames go to the sink; a remainder waits for the next round.
        qint64 take = std::min<qint64>(room, d.pending.size());
        take -= take % bytesPerFrame;
        if (take > 0) {
            const qint64 wrote = writeToSink(d, take);
            if (wrote > 0) {
                d.pending.remove(0, wrote);
                d.handedBytes += wrote;
            }
        }
    }

    // All of a decoder's audio is with the sink.
    bool handedAll(const Decoder &d) const
    {
        return d.done && d.process.bytesAvailable() == 0
            && d.pending.size() < format.bytesPerFrame();
    }

    // AE-NEXT: the answer of the tag thread. It is used only if it is for the file still named.
    void nextTagsRead(quint64 serial, const ReadResult &result)
    {
        if (!next || next->serial != serial)
            return;
        if (result.status != ReadResult::Status::Ok) {
            forgetNext(); // not found, or not music: dropped, and reported by the ordinary load
            return;
        }
        next->dec->info = result.tags.audio;
        next->infoReady = true;
    }

    // AE-NEXT: the tags of the next file are read on a thread of their own, so a file that cannot
    // be read at once does not hold back the one playing. The thread is not waited for anywhere.
    void readNextTags(const QString &path, quint64 serial)
    {
        std::shared_ptr<Mailbox> box = mailbox;
        Private *self = this; // used only inside the queued call, which an engine gone never runs
        const FfmpegAudioBackend::TagReader reader = tagReader; // a copy for the thread
        // RM-PLAY: a remote path's tags come from the source (its catalogue), never readTags; the
        // source outlives every tag read (RemoteSource's lifetime), this thread's included.
        RemoteSource *const remoteSource = source;
        const bool isRemote = remote::claimsRemote(path);
        std::thread([box, self, path, serial, reader, remoteSource, isRemote] {
            ReadResult result;
            if (isRemote)
                result = remoteSource ? remoteSource->tags(path) : ReadResult { };
            else
                result = reader ? reader(path) : readTags(path, ReadOptions { false, false });
            QMutexLocker locker(&box->lock);
            if (!box->target)
                return; // the engine is gone
            QMetaObject::invokeMethod(
                box->target, [self, serial, result] { self->nextTagsRead(serial, result); },
                Qt::QueuedConnection);
        }).detach();
    }

    // AE-NEXT: the next file's ffmpeg starts when the loaded file's has exited without an error.
    // A file that cannot follow (AE-FORMAT differs from the sink's) is dropped here.
    void startNextIfDue()
    {
        if (!next || next->started || !next->infoReady || next->revoked)
            return;
        if (!cur->done || cur->failed)
            return;
        Decoder &n = *next->dec;
        if (playbackFormat(n.info) != format) {
            forgetNext();
            return;
        }
        next->started = true;
        // RM-PLAY: a remote file asks the source for a fresh address; one it cannot give drops the
        // next file, as a start that failed does, and the ordinary load reports it.
        if (!startDecoder(n, 0).isEmpty())
            n.startFailed = true;
    }

    // AE-NEXT: a next file whose ffmpeg could not start, failed, or gave no audio is dropped.
    void dropDeadNext()
    {
        if (!next || !next->started || next->revoked || nextHanded() > 0)
            return;
        Decoder &n = *next->dec;
        const bool noAudio = n.done && n.process.bytesAvailable() == 0 && n.pending.isEmpty();
        if (n.startFailed || n.failed || noAudio)
            forgetNext();
    }

    // AE-LOST: the sink's session has failed. It is stopped and a new one is started in the same
    // format (ffmpeg goes on writing that format, so there is no other to ask for); what the failed
    // session held is lost, and nothing is decoded again. A join made and not yet heard counts as
    // heard, since the loaded file's end was in what was lost; one taken back ends there. A start
    // that is refused is tried again at the pump (retryLost), always in the session's own format
    // (never startSink: its fallback is for a load).
    void sessionLost()
    {
        sink->stop();
        retryClock.start();
        retryLast.start();
        if (!sink->start(format)) {
            retrying = true;
            return;
        }
        sessionBack();
    }

    // AE-LOST: while no session runs, a try at most every 100 ms; 2 s after the first with none
    // taken the file fails with the words of a load that finds no device, and nothing more is
    // tried.
    void retryLost()
    {
        if (retryClock.elapsed() >= kLostBoundMs) {
            retrying = false;
            failLater(QStringLiteral("No audio device could be opened."));
            return;
        }
        if (retryLast.elapsed() < kLostTryMs)
            return;
        retryLast.restart();
        if (!sink->start(format))
            return;
        retrying = false;
        sessionBack();
    }

    // AE-LOST: a new session runs; what follows is as for a session that failed and started at
    // once.
    void sessionBack()
    {
        if (nextHanded() > 0) {
            if (next->revoked)
                endAtJoin();
            else
                joinHeard();
        }
    }

    void pump()
    {
        if (!playing)
            return;
        throttleDecoder(*cur);
        if (next && next->started)
            throttleDecoder(*next->dec);
        if (cur->done && cur->failed) {
            failLater(decodeFailureMessage());
            return;
        }
        if (paused)
            return;
        // AE-LOST: no session now; nothing is handed over until one starts.
        if (retrying) {
            retryLost();
            return;
        }
        // AE-LOST: the session failed; a new one takes over in the same format.
        if (sink->failed()) {
            sessionLost();
            return;
        }
        // AE-MOVED: the system plays elsewhere now; no join is made onto this session.
        if (sink->moved() && next && nextHanded() == 0)
            forgetNext();
        handOver(*cur);
        const bool curHanded = handedAll(*cur);
        startNextIfDue();
        dropDeadNext();
        // AE-JOIN: once all of the loaded file is with the sink, the next file's samples follow in
        // the same session of the sink.
        if (curHanded && next && next->started && !next->revoked)
            handOver(*next->dec);
        reportPosition();
        // AE-HEARD, AE-REVOKE: a join is made, and the sink holds no more than the next file's
        // head.
        if (nextHanded() > 0 && sink->queuedBytes() <= nextHanded()) {
            if (next->revoked)
                endAtJoin();
            else
                joinHeard();
            return;
        }
        // AE-END: all decoded audio is with the sink and the sink has played it.
        if (curHanded && nextHanded() == 0 && sink->idle()) {
            if (next) {
                // AE-BOUND: the next file has given no sample yet; wait for it, but not for long.
                if (!boundRunning) {
                    boundClock.start();
                    boundRunning = true;
                }
                if (boundClock.elapsed() < kJoinBoundMs)
                    return;
                forgetNext();
            }
            // AE-FAIL: no audio at all from the start of a file is a failure, not an end.
            if (cur->handedBytes == 0 && startMs == 0)
                failLater(decodeFailureMessage());
            else
                finish();
        }
    }

    // AE-HEARD: the loaded file's last sample has been played, and the next file's head is all the
    // sink holds. The next file is now the loaded one: `advanced`, then `durationChanged`, then
    // positions from 0.
    void joinHeard()
    {
        std::unique_ptr<NextFile> n = std::move(next);
        next.reset();
        const quint64 token = n->token;
        const qint64 durationMs = n->dec->info.durationMs;
        stopDecoder(*cur); // its ffmpeg has exited already; this only clears it
        cur = std::move(n->dec); // the next file's decoder, with what it handed, is the loaded one
        startMs = 0;
        reportedMs = 0;
        boundRunning = false;
        const int gen = generation;
        emit owner->advanced(token);
        if (generation != gen)
            return; // a slot of `advanced` loaded or stopped something
        emit owner->durationChanged(durationMs);
        if (generation != gen)
            return;
        emit owner->positionChanged(0);
    }

    // AE-REVOKE: between the join and the moment it is heard, no more of the next file is handed
    // over. What is already with the sink stays until the loaded file has been played out.
    void revokeNext()
    {
        next->revoked = true;
        stopDecoder(*next->dec); // keeps what was handed, which says where the join is
    }

    // AE-REVOKE: the join was taken back and the sink has played the loaded file out: the sink is
    // stopped (dropping the next file's head), the final position is reported, and `ended()` comes.
    void endAtJoin()
    {
        const qint64 bytesPerFrame = format.bytesPerFrame();
        const qint64 ms = startMs + (cur->handedBytes / bytesPerFrame) * 1000 / format.sampleRate;
        halt();
        if (ms > reportedMs) {
            reportedMs = ms;
            emit owner->positionChanged(ms);
        }
        emit owner->ended();
    }

    void finish()
    {
        const qint64 ms = positionMs();
        halt();
        if (ms > reportedMs) {
            reportedMs = ms;
            emit owner->positionChanged(ms);
        }
        emit owner->ended();
    }
};

FfmpegAudioBackend::FfmpegAudioBackend(PcmSink *sink, QObject *parent, const QString &ffmpegProgram)
    : AudioBackend(parent)
    , d(new Private(this, sink, ffmpegProgram))
{
}

FfmpegAudioBackend::~FfmpegAudioBackend()
{
    d->halt();
    delete d;
}

void FfmpegAudioBackend::load(const QString &path)
{
    d->halt();
    // RM-PLAY: a remote path's tags are the source's (its catalogue), never readTags and never the
    // network; with no source it is not read at all (RM-READ).
    const bool isRemote = remote::claimsRemote(path);
    ReadResult result;
    if (isRemote)
        result = d->source ? d->source->tags(path) : ReadResult { };
    else
        result = d->tagReader ? d->tagReader(path) : readTags(path, ReadOptions { false, false });
    d->cur->path = path;
    d->cur->info = result.tags.audio;
    d->cur->gain = 1.0; // AE-VOLUME: a file's own gain is 1 when it is loaded
    d->openError.clear();
    if (isRemote && !d->source)
        d->openError = Private::noSourceWords();
    else if (isRemote && result.status == ReadResult::Status::NotFound)
        d->openError = QStringLiteral("The song is not in Navidrome's catalogue.");
    else if (result.status == ReadResult::Status::NotFound)
        d->openError = QStringLiteral("The file was not found.");
    else if (result.status == ReadResult::Status::NotAudio)
        d->openError = QStringLiteral("The file is not a music file.");
    d->loaded = true;
    d->startMs = 0;
    d->cur->handedBytes = 0;
    d->reportedMs = -1;
    if (result.status == ReadResult::Status::Ok) {
        // AE-ASYNC: reported from the event loop, and only while this file is still the one loaded.
        Private *p = d;
        const int generation = d->generation;
        const qint64 ms = result.tags.audio.durationMs;
        QTimer::singleShot(0, this, [p, generation, ms] {
            if (p->generation == generation)
                emit p->owner->durationChanged(ms);
        });
    }
}

void FfmpegAudioBackend::play()
{
    if (!d->loaded)
        return;
    if (d->playing) {
        if (d->paused) {
            d->paused = false;
            d->sink->setPaused(false);
            if (d->retrying) { // AE-LOST: play starts the tries, and the 2 s, again
                d->retryClock.restart();
                d->retryLast.restart();
            }
            d->timer.start();
        }
        return;
    }
    if (!d->openError.isEmpty()) {
        d->failLater(d->openError);
        return;
    }
    if (!d->startSink(playbackFormat(d->cur->info))) {
        d->failLater(QStringLiteral("No audio device could be opened."));
        return;
    }
    d->playing = true;
    d->cur->done = false;
    d->cur->failed = false;
    d->cur->pending.clear();
    d->boundRunning = false;
    const QString notStarted = d->startDecoder(*d->cur, d->startMs);
    if (!notStarted.isEmpty()) // RM-PLAY: no address to read (words from the source)
        d->failLater(notStarted);
    if (d->loaded) // a start that failed has already been scheduled as a failure
        d->timer.start();
}

void FfmpegAudioBackend::pause()
{
    if (!d->playing || d->paused)
        return;
    d->paused = true;
    d->sink->setPaused(true);
}

void FfmpegAudioBackend::stop()
{
    d->halt();
}

void FfmpegAudioBackend::seek(qint64 ms)
{
    if (!d->loaded)
        return;
    d->startMs = std::clamp<qint64>(ms, 0, d->cur->info.durationMs);
    d->cur->handedBytes = 0;
    d->reportedMs = -1;
    if (!d->playing)
        return;
    // Start afresh: the sink drops what it buffered and ffmpeg begins at the target.
    const bool wasPaused = d->paused;
    Private::stopDecoder(*d->cur);
    d->sink->stop();
    d->cur->pending.clear();
    d->restartNext(); // AE-SEEK: the next file is kept, and begins again from its first sample
    if (!d->startSink(d->format)) {
        d->failLater(QStringLiteral("No audio device could be opened."));
        return;
    }
    d->retrying = false; // AE-LOST: a seek that starts a session ends the tries
    if (wasPaused)
        d->sink->setPaused(true);
    // RM-PLAY: a remote file is read through a fresh address, asked for here as at a play.
    const QString notStarted = d->startDecoder(*d->cur, d->startMs);
    if (!notStarted.isEmpty())
        d->failLater(notStarted);
}

void FfmpegAudioBackend::setVolume(double linear)
{
    d->volume = qBound(0.0, linear, 1.0);
}

void FfmpegAudioBackend::setGain(double gain)
{
    d->cur->gain = gain;
}

void FfmpegAudioBackend::setNext(const QString &path, double gain, quint64 token)
{
    if (!d->loaded)
        return; // AE-NEXT: nothing is loaded for it to follow
    if (d->next && d->next->revoked)
        return; // AE-REVOKE: the join was taken back; the loaded file ends at it
    if (d->next && d->next->dec->path == path) {
        // AE-REVOKE: the same file keeps the join, with its new token and gain
        d->next->token = token;
        d->next->dec->gain = gain;
        return;
    }
    if (d->nextHanded() > 0) {
        d->revokeNext(); // another file between the join and the moment it is heard
        return;
    }
    d->forgetNext(); // AE-NEXT: replaces an earlier one
    auto n = std::make_unique<NextFile>();
    n->dec = d->makeDecoder();
    n->dec->path = path;
    n->dec->gain = gain;
    n->token = token;
    n->serial = ++d->nextSerial;
    const quint64 serial = n->serial;
    d->next = std::move(n);
    d->readNextTags(path, serial);
    // RM-PLAY, RM-PREFETCH: the head of a remote next file is asked for now, so that a join of two
    // remote files is as exact as one of two local files.
    if (d->source && remote::claimsRemote(path))
        d->source->prefetch(path);
}

void FfmpegAudioBackend::clearNext()
{
    if (!d->next)
        return;
    if (d->nextHanded() > 0) {
        if (!d->next->revoked)
            d->revokeNext(); // AE-REVOKE
        return;
    }
    d->forgetNext();
}

void FfmpegAudioBackend::setNextGain(double gain)
{
    if (d->next)
        d->next->dec->gain = gain; // the token and the file are kept
}

// AE-READER: how the engine reads a file's tags (readTags by default).
void FfmpegAudioBackend::setTagReader(TagReader reader)
{
    d->tagReader = std::move(reader);
}

// RM-PLAY: where a remote path's bytes and tags come from (not owned; it outlives this backend).
void FfmpegAudioBackend::setRemoteSource(RemoteSource *source)
{
    d->source = source;
}

bool FfmpegAudioBackend::playsRemote() const
{
    return d->source != nullptr;
}

}
