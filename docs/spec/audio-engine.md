# The audio engine

How a file becomes sound: ffmpeg decodes it to plain samples in a child
process, and the engine feeds those samples to a sink a little at a time.

This document is the contract for `src/core/playback/audioengine.h`. The
locked test `tests/locked/tst_audioengine.cpp` checks it with real ffmpeg
and real files, and a sink that only counts.

The engine is an `AudioBackend` for the player (player.md): one file at a
time, load, play, pause, stop, seek, volume. The sink (`PcmSink`) is where
sound leaves the program. The sink that talks to the sound card is another
plan; nothing here needs a device.

## Sources

| Tag | Source |
|---|---|
| FF | ffmpeg documentation, "Main options" (`-ss` before `-i`, `-map`, `-vn`) and the `f32le` raw format: https://ffmpeg.org/ffmpeg.html |
| AE-… | A linuxBee decision. |

Nothing in this document copies MusicBee's player; it only
has to play every format linuxBee reads.

Why not Qt Multimedia's player: tried on 2026-11-13 with Qt 6.12, it never
reported the end of a file when no sound device was attached, which makes
it impossible to test without one. ffmpeg is already required for
converting and for volume analysis.

## AE-FORMAT

Samples are 32-bit floats in the machine's byte order, channels
interleaved. `playbackFormat(info)` chooses the rest from the file:

- the file's own sample rate when it is from 8000 to 192000 Hz, otherwise
  44100;
- one channel for a mono file, two for everything else (more than two are
  mixed down).

If the sink refuses that format, the engine offers 48000 Hz stereo and has
ffmpeg resample. If the sink refuses that too, the file fails with
`No audio device could be opened.` (AE-FAIL).

## AE-ARGS

`decodeArguments(path, startMs, format)` is exactly:

```
-v error -nostdin [-ss SECONDS] -i PATH -map 0:a:0 -vn -sn -dn
-f f32le -acodec pcm_f32le -ar RATE -ac CHANNELS pipe:1
```

`-ss` and its value are present only when `startMs` is above 0; the value
is seconds with three decimals (`83.456`). The path is one argument, as
given.

## AE-ASYNC

No signal is emitted from inside a call to `load`, `play`, `pause`,
`stop`, `seek` or `setVolume`. Whatever a call leads to is reported from
the event loop afterwards.

After `stop()` or a new `load()`, nothing more is reported about the file
that was loaded before.

## AE-LOAD

`load(path)` stops whatever was loaded, then reads the file's length and
format with the tag reader. `durationChanged(ms)` follows, with the length
the tag reader gives. Nothing is decoded and the sink is not touched until
`play()`.

A file the tag reader cannot find or does not take for music is still
"loaded": the failure is reported when it is played (AE-FAIL).

## AE-PLAY

`play()` with a file loaded and not already playing: starts the sink with
the format (AE-FORMAT) if it is not started, starts ffmpeg (AE-ARGS) if it
is not running, and begins to move samples.

- The sink is offered only what `bytesFree()` says it will take, and only
  whole frames.
- Every sample is multiplied by the volume first (AE-VOLUME).
- With nothing loaded, `play()`, `pause()` and `seek()` do nothing.

## AE-POSITION

The position is the place playback started from, plus the samples the
sink has played since: those handed to it, less those it still holds
(AE-QUEUED). (G-1b, design-13 §8: on the owner's machine Qt's device
buffer is 250 ms, so a position of what was handed ran a quarter of a second
ahead of what is heard.) `positionChanged(ms)` is emitted as it
advances, also while nothing is handed (the sink playing out what it
holds, as at the end of a file): not more often than once per 100 ms of
music, only once something was handed since the start or the last seek,
always rising between seeks, and once more with the final position just
before `ended()`.

## AE-QUEUED

A sink says how much of what it was written it still holds unplayed
(`queuedBytes()`, whole frames). A sink that does not say holds nothing,
and positions are then what was handed, as before G-1b. Stopping the
sink (AE-SEEK, AE-STOP) drops what it held, so positions after a seek
start from the target.

## AE-END

When ffmpeg has finished without error, every sample has been handed to
the sink, and the sink says it is idle (it has played what it was given),
the engine stops the sink, lets go of the file, and emits `ended()`. Not
before the sink is idle: the last notes are not cut off.

## AE-PAUSE

`pause()` while playing tells the sink to pause and hands it nothing more.
`play()` resumes with the next sample: none is lost and none repeated, and
the sink is not restarted.

## AE-SEEK

`seek(ms)` with a file loaded: the target is held between 0 and the file's
length. What the sink has buffered is dropped (the sink is stopped and
started again), ffmpeg is started afresh at the target, and positions
continue from the target. A paused engine stays paused. A seek before
`play()` only sets where playing will start.

A seek to the very end leads to `ended()`, not to an error.

A seek keeps the next file (AE-NEXT). A seek between the join and the
moment it is heard (AE-HEARD) belongs to the file being heard: it plays
from the target, and the next file begins again from its first sample.
A seek after a join is taken back (AE-REVOKE) drops the next file.

## AE-VOLUME

`setVolume(linear)` takes 0 to 1, pulling other values into range, and
applies to samples handed over from then on. The engine never amplifies.
At 0 the file is still played, as silence.

Each file has a gain of its own (G-1; design-13 §8, change 1): 1 when it
is loaded, `setGain(g)` for the file loaded, and the one given with
`setNext` or by `setNextGain(g)` for the next. A sample is multiplied by
the volume times its own file's gain, the product held between 0 and 1,
so at a join the factor changes at the join's sample. A change of volume
or gain never changes the next file or its token.

A change of volume or gain applies to samples handed over from then on,
the next file's included: its head already with the sink (up to the
sink's buffer, 250 ms on the owner's machine) keeps the factor it was
handed at. The player telling the volume and factor again at `advanced`
cannot reach those samples either (the review of G-1, item 3).

## AE-NEXT

`setNext(path, gain, token)` names the file to follow the loaded one
(gapless; design-13). It replaces an earlier one, and does nothing when
no file is loaded. `clearNext()` forgets it. `load` and `stop` forget it
too; `seek` keeps it (AE-SEEK).

- The next file's tags are read on a thread of their own, so a file that
  cannot be read at once (a slow or dead mount) does not hold back the
  one playing. `setNext` returns at once.
- Its ffmpeg starts when the loaded file's ffmpeg has exited without an
  error, not before.
- It is dropped, without a report, when it cannot follow: its sample rate
  or channels (AE-FORMAT) differ from the loaded file's, it is not found
  or not a music file, or its ffmpeg fails or gives no audio. The loaded
  file then ends with `ended()` as before (AE-END), and the player loads
  the next one the ordinary way, which reports what is wrong with it.
- A backend that does not join (the default of `AudioBackend`) ignores
  all of this and never emits `advanced`.

## AE-READER

`setTagReader(reader)` sets how the engine reads a file's tags: `readTags`
until one is set. It is called for the file loaded, on the engine's
thread, and for the next file on a thread of its own (AE-NEXT), so a
reader must be safe on any thread. It is there for tests: a reader that
stalls stands in for a dead mount, which no test machine has (G-1L; the
review of G-1, item 1).

## AE-JOIN

When all of the loaded file's samples have been handed to the sink and
the next file's ffmpeg gives samples, they follow in the same session of
the sink: no stop, no start, no wait for the sink to be idle. The bytes
across the join are the two files' decodes end to end, each scaled by
its own gain (AE-VOLUME).

## AE-HEARD

The join is heard when the sink has played the loaded file's last sample
(AE-QUEUED: it holds no more than the next file's head). Then, in this
order: `advanced(token)` with the next file's token, `durationChanged`
with its length, and its positions from 0. Until then the positions are
the loaded file's, and the next file can be taken back (AE-REVOKE).

## AE-REVOKE

Between the join and the moment it is heard, `clearNext()`, or a
`setNext` of another path, takes the join back: no more of the next file
is handed over, and when the sink has played the loaded file's last
sample it is stopped, dropping the next file's head, the final position
is reported, and `ended()` comes, not `advanced`. A `setNext` of the same
path keeps the join, with its new token and gain.

Once a join is taken back, a `setNext` of any path is ignored until the
loaded file has ended: the player's ordinary load follows the end. A
`setNext` of another path in the window takes the join back and is not
kept as the next file either (the review of G-1, item 7: both end the
loaded file whole and play no wrong sample).

## AE-BOUND

When the loaded file has been played out (AE-END) and a next file has
given no sample yet, the session waits for it at most 500 ms. If its
samples come in time they are joined in the same session (a gap of the
wait's length); otherwise it is dropped and the loaded file ends with
`ended()`.

The wait runs once, from the moment the loaded file was played out
(G-2; the review of G-1: two replacements gave 1,110 ms of silence). A
`setNext` that replaces the next file during it, or a next file dropped
during it, does not start it again; only a stop, a load, a seek, a play
or a join does. A replaced next file that has not answered when the wait
is over is dropped like the first.

## AE-LOST

With gapless (AE-JOIN) one session of the sink lasts a whole queue, and
the system's stream does not reconnect itself (design-13 §8, the
consult's risk 2). So when the sink says its session has failed
(`failed()`: its device went away, or it stalled) while playing, the
engine stops it and starts a new one in the same format, and goes on
handing over from where it was: nothing is decoded again or skipped,
and what the failed session held is lost. A join made and not yet heard
counts as heard (`advanced`), since the loaded file's end was in what was
lost; one taken back ends there (AE-REVOKE). A sink that does not say
never fails.

**A new session that cannot start is tried again, for a while** (round 2;
the review of G-1c saw a device taken away and Qt still naming it as the
default for some milliseconds, so the first start was refused and the
file failed, where a start 0.5 s later took the new default):
- the first try is at once, then one at most every 100 ms, while
  playing;
- every try asks for the session's own format: ffmpeg goes on writing
  that format, so a device that will only take another is not given it
  (the fallback of AE-FORMAT is for a load, not for this);
- nothing is handed over until a session starts; what was not handed
  over then goes to the new session, as above;
- paused, nothing is tried; play starts the tries, and the time, again; the first try after play
  comes 100 ms after it, not at once (G1C-LOCKS, the review's choice (a), ruled);
- a seek, a stop or a load ends the tries; a seek's own start follows AE-SEEK, so a seek whose start
  is refused fails the file at once, without the 2 s (ruled);
- so a device that is never back is tried 20 times, at 0 to 1900 ms (ruled; the spec's "2 s after
  the first try" is that, and no 21st try is made at 2000 ms);
- 2 s after the first try with none taken, the file fails with "No
  audio device could be opened.", not silence, and nothing more is
  tried.

## AE-MOVED

When the sink says the system now plays to another device than its
session's (`moved()`), no new join is made: a next file with nothing
handed over yet is dropped, the loaded file ends with `ended()`, and the
player's ordinary load opens a session on the new device. A join already
made goes on.

## AE-KNOWN-STOPWAIT

Known, not reproduced (the review of G-1, item 6): ending an ffmpeg waits
up to 1 s for it to go. A next file's ffmpeg in uninterruptible sleep on
a dead network mount would hold the engine's thread that long on
`clearNext`, a seek or a join taken back, while the loaded file plays (a
gap of up to 1 s). Bounding it means leaving the child to be reaped
later, which no test machine can show; it waits for a report.

## AE-STOP

`stop()` ends ffmpeg, stops the sink and forgets the file, at once. The
file is no longer open. Destroying the engine does the same: no child
process is left behind.

## AE-MEMORY

ffmpeg decodes far faster than music plays. The engine must not let the
decoded audio pile up: it holds back the decoder so that no more than a
few megabytes wait in the program at any time, however long the file.
(The test plays twenty minutes of silence, 400 MB once decoded, to a slow
sink for five seconds and checks that the program has grown
by less than 24 MB.)

## AE-FAIL

`failed(message)` is emitted once, and `ended()` is not, when a file
cannot be played. The sink is stopped and the engine is ready for the next
`load`.

| When | Message |
|---|---|
| the tag reader does not find the file | `The file was not found.` |
| the tag reader does not take it for music | `The file is not a music file.` |
| the sink takes neither format | `No audio device could be opened.` |
| ffmpeg cannot be started | `ffmpeg was not found.` |
| ffmpeg ends with an error, or gives no audio at all for a file played from its start | the last line ffmpeg wrote to its error output, or `The file cannot be played.` when it wrote none |

## Not in this version

- Crossfade, and removing or adding silence at a join (gapless is in:
  AE-NEXT to AE-BOUND).
- The next file at another sample rate: no join (AE-NEXT).
- Volume above 1 (a pre-amp), an equaliser, other effects.
- Streams and anything that is not a local file.
- Choosing the output device (the sink's business).
- Bit-perfect output: samples are floats, and the volume is applied in
  software.

## Open questions

| Rule | Question |
|---|---|
| AE-FORMAT | Whether hi-res files should be played at their own rate (as now) or at the device's preferred rate. To be judged by ear on a real device. |
| AE-SEEK | Whether a seek is quick enough on large files and network drives, since each one starts ffmpeg again. |
