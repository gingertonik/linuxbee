# Converting files

`convertFile(job)` turns one music file into another format. ffmpeg does
the audio; linuxBee's own tag reader and writer carry the tags and pictures
across, so a field means the same thing before and after whatever the two
formats are.

This document is the contract for `src/core/convert/converter.h` and for
`linuxbeectl convert`. The locked tests `tests/locked/tst_convert.cpp` and
`tests/locked/cli_convert.sh` check it on the fixtures in
`tests/data/convert/`.

ffmpeg is a separate program that must be installed. It is run as a child
process and never linked.

## Sources

| Tag | Source |
|---|---|
| W-CF | MusicBee wiki, "Convert Format": https://musicbee.fandom.com/wiki/Convert_Format |
| FF | The ffmpeg manuals: https://ffmpeg.org/ffmpeg.html , https://ffmpeg.org/ffmpeg-codecs.html , https://ffmpeg.org/ffmpeg-formats.html |
| GEN | `tests/data/convert/make_fixtures.py` |
| C-… | A linuxBee decision. |

Pages were read on 2026-11-13. The manuals carry no version; the proofs for
this document were run with ffmpeg n9.0.2.

What MusicBee documents (W-CF): a choice of output format and of an
"encoding profile"; output to a new folder with sub-folders from the naming
template, or beside the source; converted files keep their tags; artwork is
carried over; an option to skip a file whose output exists and only bring
its tags in step. It gives no bitrate for any profile, so the presets below
are linuxBee's own.

Checked again on 2026-11-20. Each wiki page, the MusicBee version it says it
describes, and when it was last edited: "Convert Format" (2.1.4923;
2016-10-26). The page on converting is the oldest in use; what it says of a
current MusicBee is a guess.

## 1. Formats

### C-FORMATS

| `AudioFormat` | id | File extension | ffmpeg encoder | ffmpeg muxer | Lossless |
|---|---|---|---|---|---|
| Mp3 | `mp3` | `mp3` | `libmp3lame` | `mp3` | no |
| Flac | `flac` | `flac` | `flac` | `flac` | yes |
| OggVorbis | `ogg` | `ogg` | `libvorbis` | `ogg` | no |
| Opus | `opus` | `opus` | `libopus` | `opus` | no |
| Aac | `aac` | `m4a` | `aac` | `ipod` | no |
| Alac | `alac` | `m4a` | `alac` | `ipod` | yes |
| Wav | `wav` | `wav` | `pcm_s16le`, `pcm_s24le`, `pcm_s32le` | `wav` | yes |
| WavPack | `wavpack` | `wv` | `wavpack` | `wv` | yes |

`formatFromId` ignores case. Any source that `readTags` accepts and ffmpeg
can decode may be converted.

### C-PRESETS

`encoderPresets()` returns these, in this order. The first is the default.

| id | Name | Settings |
|---|---|---|
| `mp3-320` | MP3 320 kbps (CBR) | Mp3, bitrate 320 |
| `mp3-v0` | MP3 V0 (VBR, about 245 kbps) | Mp3, quality 0 |
| `mp3-v2` | MP3 V2 (VBR, about 190 kbps) | Mp3, quality 2 |
| `mp3-192` | MP3 192 kbps (CBR) | Mp3, bitrate 192 |
| `mp3-128` | MP3 128 kbps (CBR) | Mp3, bitrate 128 |
| `flac` | FLAC | Flac, compression level 5 |
| `flac-8` | FLAC (smallest files) | Flac, compression level 8 |
| `flac-cd` | FLAC, 16-bit 44.1 kHz | Flac, level 5, sample rate 44100, bit depth 16 |
| `ogg-q5` | Ogg Vorbis q5 (about 160 kbps) | OggVorbis, quality 5 |
| `ogg-q8` | Ogg Vorbis q8 (about 256 kbps) | OggVorbis, quality 8 |
| `opus-128` | Opus 128 kbps | Opus, bitrate 128 |
| `opus-96` | Opus 96 kbps | Opus, bitrate 96 |
| `opus-192` | Opus 192 kbps | Opus, bitrate 192 |
| `aac-256` | AAC 256 kbps | Aac, bitrate 256 |
| `aac-160` | AAC 160 kbps | Aac, bitrate 160 |
| `alac` | Apple Lossless | Alac |
| `wav` | WAV | Wav |
| `wavpack` | WavPack | WavPack |

Everything a row does not mention is left at "keep what the source has"
(sample rate 0, bit depth 0, channels 0, compression level -1).

## 2. Settings

### C-RATE

A lossy format is set by bitrate or by quality (`rateControl`):

| Format | Bitrate | Quality |
|---|---|---|
| Mp3 | constant bitrate; one of 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 | LAME's V level, a whole number 0 (best) to 9 |
| OggVorbis | average bitrate, 32 to 512 | -1 to 10 (best), fractions allowed |
| Opus | 6 to 510 (ffmpeg's default variable mode) | not offered |
| Aac | 32 to 512 | not offered |

Lossless formats ignore `rateControl`, `bitrateKbps` and `quality`.

### C-VALID

`validateSettings` returns one line per problem, each starting with the
name of the setting and a colon:

- `bitrate:` or `quality:` outside C-RATE, for the control that is selected;
- `bit depth:` set (not 0) on a lossy format; not 16, 24 or 32 on a lossless
  one; 32 on Alac;
- `compression level:` -1 means "not set" and is valid on every format. A
  level that is set is a problem on anything but Flac, and on Flac when it
  is outside 0 to 12;
- `sample rate:` not 0 and not one of 8000, 11025, 12000, 16000, 22050,
  24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000; above 48000 on
  Mp3; on Opus anything but 8000, 12000, 16000, 24000, 48000;
- `channels:` not 0, 1 or 2.

### C-DEPTH

For a lossless target the bit depth is `bitDepth` when it is set. Otherwise
it is the source's `bitsPerSample` when that is 24 or 32, and 16 in every
other case (a 16-bit source, an 8-bit one, a lossy source that has no bit
depth). Alac has no 32: it gets 24.

With sample rate 0 no rate is asked for. ffmpeg keeps the source's rate
when the encoder can hold it and otherwise picks the nearest it can (a
96 kHz file becomes 48 kHz as MP3 or Opus).

### C-ARGS

`ffmpegArguments(input, output, settings, sourceBitsPerSample)` returns, in
this order:

```
-nostdin -hide_banner -loglevel error -nostats -progress pipe:1 -y
-i INPUT -map 0:a:0 -map_metadata -1 -map_chapters -1 -fflags +bitexact
<encoder arguments>
[-ar RATE]            when sampleRateHz is not 0
[-ac CHANNELS]        when channels is not 0
-f MUXER OUTPUT
```

Only the first audio stream is taken. No tag, chapter or picture is copied
by ffmpeg (C-TAGS does that), and `+bitexact` keeps ffmpeg from writing its
own "encoder" tag.

Encoder arguments:

| Case | Arguments |
|---|---|
| Mp3, bitrate | `-c:a libmp3lame -b:a 320k` |
| Mp3, quality | `-c:a libmp3lame -q:a 0` |
| OggVorbis, quality | `-c:a libvorbis -q:a 6.5` |
| OggVorbis, bitrate | `-c:a libvorbis -b:a 192k` |
| Opus | `-c:a libopus -b:a 128k` |
| Aac | `-c:a aac -b:a 256k` |
| Flac | `-c:a flac`, then `-compression_level N` when the level is not -1, then the depth arguments with `s16` and `s32` |
| Alac | `-c:a alac`, then the depth arguments with `s16p` and `s32p` |
| WavPack | `-c:a wavpack`, then the depth arguments with `s16p` and `s32p` |
| Wav | `-c:a pcm_s16le`, `pcm_s24le` or `pcm_s32le` by depth |

Depth arguments: 16 is `-sample_fmt s16` (or `s16p`); 24 is
`-sample_fmt s32 -bits_per_raw_sample 24` (or `s32p`); 32 is
`-sample_fmt s32` (or `s32p`).

A quality is printed with no trailing zeros: `0`, `6.5`.

## 3. Converting

### C-STEPS

1. Invalid settings (C-VALID) or an empty destination: `InvalidJob`, with
   the problems joined by `"; "` in `message`.
2. Read the source with `readTags`. Not found: `SourceNotFound`, unless
   a name in its path is not valid UTF-8 (delete-files.md, NM-UTF8):
   then `InvalidJob`, with that rule's words as the message. Not audio:
   `SourceNotAudio`.
3. If the destination names the source file itself: `InvalidJob`.
4. If the destination exists: C-EXISTS.
5. Call the progress function with 0. If it returns false: `Cancelled`.
6. Create the destination's folders.
7. Run ffmpeg, writing to the part file (C-CLEAN), reporting progress
   (C-PROGRESS).
   Then the part file is looked at (C-WHOLE).
8. Copy the tags to the part file (C-TAGS).
9. Move the part file onto the destination, replacing it when C-EXISTS said
   to overwrite. Call the progress function with 1. `Converted`, with
   `outputPath` set. The file is finished by then: what that last call
   answers changes nothing.

The source is never opened for writing.

### C-EXISTS

When the destination exists already:

| `ifExists` | What happens |
|---|---|
| Skip (default) | `Skipped`. Nothing is run or written. `outputPath` is the destination. |
| Overwrite | The conversion runs. The old file is replaced only at step 9, so a failed or cancelled run leaves it as it was. |
| Rename | The result goes to the first free name from `uniqueRelativePath` (`song_1.mp3`, `song_2.mp3`: P-DUP in `docs/spec/paths.md`). Two conversions started at the same moment into one folder may both choose the same free name; then one of them ends `Failed` and no file is overwritten. Callers that run several at once give each its own destination (convert-batch.md). |
| UpdateTags | ffmpeg is not run. C-TAGS is applied to the existing file as C-UPDATE says: `TagsUpdated`. With `copyTags` false this is `Skipped`. (W-CF: "skip conversion when the output exists and sync tags only".) |

**What "exists" is.** The name is asked, not what it leads to
(`lstat`): a link is there, also one that leads nowhere. (Review of
fix-95, 2026-11-19: such a link counted as nothing. The conversion
ran, and failed at the last step with words that were untrue.) Skip
leaves it, and UpdateTags with `copyTags` false. Keep both passes it
over. Overwrite replaces the link itself, never the file it leads to.

### C-TAGS

With `copyTags` true the target ends up with the source's tags, written
with `writeTags` and `job.tagOptions`:

- every catalogue field is set to the source's values, and fields the
  source lacks are removed;
- every `other` tag of the source is set, except `ENCODER`, `ENCODING`,
  `ENCODERSETTINGS` and `LENGTH`, which describe the source's encoding; an
  `other` tag the target has and the source lacks is removed;
- with `copyPictures` true the pictures become the source's pictures; with
  it false the target's pictures are not touched (a fresh file has none).

If `writeTags` refuses some entries (`InvalidChange`), those entries are
dropped, each is reported in `warnings` as `not copied: ` followed by the
problem line, and the rest is written. Any other failure to write the tags
makes the job `Failed`.

With `copyTags` false no tag and no picture is written; the file holds only
what the encoder put there itself (ffmpeg's Ogg writer adds an `ENCODER`
comment).

### C-UPDATE

(fix-b; write-path audit part 3, F3. "Update its tags only" emptied
every field the original lacked, removed every other tag, and put the
original's pictures (none) in place of the cover: the user's lyrics,
rating, comment, own keys and cover were gone, and the file was
counted "converted".)

On the existing file of UpdateTags, C-TAGS **adds and changes, and
never removes**:

- every field and `other` tag the original has is set to the
  original's values (the encoding tags apart, as C-TAGS);
- a field or tag the original lacks is left as the file has it;
- with `copyPictures` true, an original that has pictures gives them;
  one that has none leaves the file's pictures as they are.

A tag removed from the original therefore stays on the converted file.
Overwrite makes a fresh copy.

**A file that is not its conversion is refused.** When the existing
file's length and the original's differ by more than 500 ms, nothing
is written to it, and the job is `Failed` with `the file there is not a
conversion of this one: their lengths differ`.

### C-TAGS and a file that is not saved

When the file the tags go to is refused as `HardLinked` or
`ChangedOnDisk` (tag-safe-save.md), C-TAGS answers
`the tags could not be written: <the line>`, and the file is as it
was. This is reached by "update tags" on an output file that has
another name.

### C-PROGRESS

The progress function is called first with exactly 0, before ffmpeg
starts. While ffmpeg runs it is called for each `out_time_us=N` line ffmpeg
prints, with N divided by the source's length in microseconds, never less
than the previous value and never more than 0.99. After a successful job it
is called once with exactly 1.

An encoder that says nothing can still be stopped: while ffmpeg runs the
function is asked at least about once a second. When a second has gone by
without an `out_time_us` line, it is called again with the value it was
last given (0 before the first line).

Whenever it returns false the job stops: ffmpeg is killed and the result is
`Cancelled`.

### C-ENCODER

- ffmpeg cannot be started: `EncoderMissing`.
- ffmpeg exits with a failure: `Failed`. `message` is the last non-empty
  line it wrote to standard error, trimmed, or `ffmpeg failed` when it wrote
  nothing.

### C-WHOLE: the encoder is not taken at its word

(Found by the write-path audit, part 3, 2026-11-18: an encoder that
ended well was believed whatever it had written. With Overwrite a
short result replaced the user's file, which was deleted. With no
tags to copy, a result that was no sound at all went through.)

After ffmpeg has ended well and before anything else is done, the part
file is read with `readTags`, whether or not tags are to be copied:

- it cannot be read as music (or is not there): `Failed`, `the
  converted file could not be read`;
- **its length is more than one second less than the source's**
  (`durationMs` of each, as `readTags` gives them): `Failed`, `the
  converted file is shorter than the source`. A source whose length
  is not known (0) is not compared.
- **A source under two seconds:** the allowance is half the length
  compared with, and never under a quarter of a second. (With a flat
  second, a source of a second or less was not compared at all.) So:
  1000 ms from 2 s up; half the length from 0.5 s to 2 s; 250 ms
  below. This allowance is the one meant wherever this section or
  C-REPLACE says "shorter".

Either way the part file is removed and the destination is as it was
(C-CLEAN).

Why a second, and not a share of the length: an hour-long file may
not lose half a minute unseen. Lengths are read from headers; on the
251 files of a review of this project (MP3, FLAC, M4A, Opus) the length
read was never more than 71 ms above what ffmpeg decodes.

Known and left:

- Where no file is replaced, the length is the one the result's own
  header states. A result that states its whole length and plays
  short passes there, and is said to be `converted`; nothing of the
  user's is lost by it. Where a file is replaced: C-REPLACE.
- A source whose header overstates its length by more than a second
  (an old MP3 of changing bitrate with no length header) cannot be
  converted: it fails with the second message. None was among the 251.
- What ffmpeg writes to standard error while ending well is not
  shown. It did so for 28 of the 251, and each of those decoded to
  its whole length, so a complaint alone does not fail a job.

### C-REPLACE: what replaces a file is played through first

(Found by the review of fix-85, 2026-11-18, with a real ffmpeg that
ended well every time. A FLAC with a bad stretch, converted to Opus
or AAC, gives a file whose header states the whole length and which
plays seconds short. An MP3 that was itself cut off, and says
nothing of it, converts whole to a short file. With Overwrite each
replaced the good conversion that was there.)

When the destination is there and this run is to replace it
(C-EXISTS, Overwrite), then after C-WHOLE and before the tags:

1. **The part file's sound is counted** by playing it through: the
   samples of every frame of its first audio stream as `ffprobe`
   decodes them, over the sample rate. `ffprobe` is the one in the
   folder of `ffmpegPath` when that names a folder and one is there,
   else the one on the path. Where it cannot be counted (no
   `ffprobe`, it fails, or no frame comes): `Failed`, `the converted
   file could not be played through to check it`.
2. The count is shorter than the source's length (`durationMs`; not
   compared when 0): `Failed`, `the converted file is shorter than
   the source`.
3. The count is shorter than the length of the file that is there
   (`durationMs` as `readTags` gives it; not compared when the file
   cannot be read as music or its length is 0): `Failed`, `the
   converted file is shorter than the file it would replace; remove
   that file first if this is meant`.

Each time the part file is removed and the file that is there is as
it was (C-CLEAN).

Point 3 refuses a wanted case too: a source that was cut shorter on
purpose, converted again over its older, longer conversion. The
message says what to do. The other way round, a good file lost
unseen, cannot be mended afterwards.

The cost is one decode of the result, and only where a file is
replaced. A conversion to a new name needs no `ffprobe` and is not
played through.

Known and left: the file that is there is measured by its header,
and the source too. A source whose own header overstates it fails as
in C-WHOLE.

**The count is watched.** (Found by the review of fix-85b,
2026-11-18: ffprobe was waited for without end, and nobody was asked
meanwhile. One that hung stopped a whole batch, and Cancel was not
answered.)

- While ffprobe counts, the progress function is asked as while
  ffmpeg runs and says nothing (C-PROGRESS): about once a second,
  with the value it was last given. When it returns false ffprobe is
  ended, the part file is removed and the result is `Cancelled`.
- When ffprobe has printed nothing for `countSilenceMs` of the job
  (30,000 when none is given), it is ended, and the job is `Failed`:
  `the converted file could not be checked: ffprobe gave no answer`.
  The part file is removed, and the file that is there stays.
- The limit is on silence, not on the whole count. ffprobe prints as
  it plays, so a long file on a slow disk is not ended while it goes
  on. Only a frame with samples (`nb_samples` above 0) breaks the
  silence: lines that count nothing, however many, are silence.
- **A count that does not end.** (Review of fix-97, 2026-11-19: an
  ffprobe that printed for ever held the conversion for ever.) When
  more has been counted than ten times the length the part file's
  own header states, and a minute more, ffprobe is ended and the job
  is `Failed`: `the converted file could not be checked: ffprobe
  counted far more than the file's length`. The samples are taken at
  the rate that header states; there is no such limit when it states
  none. The part file is removed, and the file that is there stays.
- Known and left. A check that counts slowly is not ended: the
  limit is in samples, not in time, and each frame with samples
  starts the 30 seconds again. One frame a second holds a conversion
  of a 30-second file for hours. Cancel still answers at once.
- Known and left, from reading and not measured: a part file whose
  header states a rate and a length of 0 has a limit of one minute
  of samples, and a good file longer than that would be refused
  with `counted far more`. No file of the reviews did this.
- Known and left: the 30 seconds are the same on every disk. The
  part file was written and read a moment before the count, so a
  disk that sleeps is awake by then. An ffprobe that itself lies on
  a sleeping disk can fail a good result; the file that is there
  stays.
- "Ended" is: killed, and waited for.

### C-PLACE: the move into place replaces only the file it saw

(Found by the review of fix-85b, 2026-11-18. The last step set aside
and removed whatever was at the destination by then. A file that
another program put at a name that was free when the conversion
began was replaced, in Keep both and in Skip: against "no file is
overwritten". Made tighter after the review of fix-95, 2026-11-19.)

What is at the name the result is to have is looked at once, when
C-EXISTS has answered: nothing, or a file, known by what the system
says of it (`lstat`), not by its name: its device and its number,
its size, the time of its contents and the time of its record.

At step 9:

- **Nothing was seen there.** The part file is given the name by a
  move that never replaces. When a file has the name by now:
  - Keep both (`Rename`): the next free name is taken (P-DUP, from
    the destination asked for), and that move never replaces either.
    So on until one is free. `outputPath` is the name it got.
  - Skip, and Overwrite: `Failed`, `a file appeared at the
    destination while converting; it was not replaced`.
- **A file was seen there** (Overwrite, C-REPLACE). It is replaced
  when the file at the name is still that file, and as it was.
  Otherwise `Failed`, and what is at the name stays:
  - another file has the name (the device or the number is another):
    `a file appeared at the destination while converting; it was not
    replaced`;
  - it is that file, and its size or one of its two times is another:
    `the file at the destination was changed while converting; it was
    not replaced`. (A file that is removed, and another written at
    once, can be given the same number. And a file written again in
    place is no longer the one C-REPLACE measured.)
  - nothing has the name: `the file at the destination was removed
    while converting; the converted file was not put there`.

**The move that never replaces** is `renameat2` with
`RENAME_NOREPLACE`. Where that answers that it cannot be done on this
disk (`EINVAL`, `ENOSYS`, `ENOTSUP`, `EOPNOTSUPP`), the part file is
given a second name (`link`), which never replaces either, and its
own name is then taken away (`unlink`). A name that is taken
(`EEXIST`) is the same in both ways.

- Where the disk has no second names either (`link` answers `EPERM`,
  `ENOSYS`, `ENOTSUP` or `EOPNOTSUPP`): `Failed`, `the converted file
  could not be put in place: this disk can neither move a file
  without replacing one nor give it a second name`. No call that can
  replace is ever made in its stead.
- When the part file's own name cannot be taken away: `Converted`.
  The result is whole and has its name. The part file's name stays
  beside it, a second name of the same file, until the next
  conversion to that name (C-CLEAN).
- Any other failure of the move: `Failed`, `could not move the
  converted file into place`.

**The three calls are the job's own**: `ConvertJob::placeIo`
(`convert/place_io.h`) holds the move that never replaces, the
second name and the taking away. A job made without one has the
system's. Every such call of step 9 is made through it, so that a
test can answer as another disk would, or put a file at the name at
the very moment of the move. Nothing but a test gives others.

A failed job leaves the file that is at the name as it is, and the
part file is removed (C-CLEAN).

Known and left:

- In Overwrite, between the last look and the move itself, there is
  still a moment; it is two system calls long.
- A file that was seen and has only been touched since, or tagged by
  another program, is not replaced either. The conversion is run
  again.
- On a disk with neither call a conversion to a name that is free
  fails, and says why. Earlier versions moved the file there with a
  call that replaces. One that replaces a file that is there
  (Overwrite) still converts: the file seen is replaced by a plain
  rename. Such disks are some FUSE ones (rclone, gvfs, exfat-fuse);
  sshfs 3 is not one.

### C-TAGCOPY-HOOK: a test's stand-in for step 8

`ConvertJob::copyTagsHook`, when set and `copyTags` is true, is called
in step 8 with the part file's path in place of the tag copy, with the
part file unlocked exactly as for the copy; its answer is taken as the
copy's (empty: the tags were carried; otherwise the failure's words, and
the conversion fails with them). Unset, the tag copy runs. It lets a
test rename another file onto the part name while "the tags" are
carried, and so lock C-CLEAN's failed tag copy (fix-h2a2e).

### C-CLEAN

ffmpeg writes to a part file in the destination's folder. Its name is
`.lbpart-` + six characters chosen at random from `a` to `z` and `0` to
`9` + `-` + the destination's own file name: for `song.mp3`,
`.lbpart-k3x9qa-song.mp3`. If a file of that name exists, another is
chosen. (The same pattern as a safe tag save, tag-safe-save.md.) For a
destination whose name is more than 240 bytes, a long name is shortened in it as tag-safe-save.md, NM-SCRATCH
says, so that the part file's name, and the safe save's copy of it
when the tags are carried, stays within 255 bytes.

A conversion never removes a file it did not make. In particular a file
called `song.part.mp3`, `song.part` or anything else is the user's and is
left alone. The one exception is what an earlier conversion of this very
destination left behind when it was killed: files in the destination's
folder named exactly `.lbpart-`, six such characters, `-` and the
destination's file name are removed before ffmpeg starts, unless
somebody holds one (tag-safe-save.md, NM-SCRATCH-HOLD): that is a
conversion at work, and it stays. Nor is such a file taken when it is
not a regular file, when it has more than one name (a hard link: taking
the name would take a name of another file), or when it belongs to
another user: the same three as a save's sweep (tag-safe-save.md,
WS-KILLED; CONV-SWEEP, the review of SAFE-COPY-2, item 4: the
conversion's sweep took the name of a hard link). None of these is
said: the conversion goes on, and the file stays as it was.

The converter makes the part file itself (new, never through a link,
mode 0644) and holds it before ffmpeg starts; ffmpeg's `-y` writes into
that same file. The hold lasts until the result is in place or the part
file is removed. Carrying the tags is a safe save (tag-safe-save.md),
which puts a new file at the part file's path; the converter holds that
one at once. Immediately after ffmpeg ends, and again immediately
before the move into place, the file at the part file's path must be
the one the converter holds (the same disk and number). When it is not,
nothing is put in place, the file at that path is not removed (it is
not the converter's), and the result is Failed with `the converted file
was replaced by another program while it was made; it was not put in
place`.

Known and left: between the converter letting go and the save taking
the file, and between the save's rename and the converter's new hold,
nobody holds the part file. In that gap the sweep cannot take the part file
(library.md, L-LEFTOVERS): ffmpeg has just written it, so its last
change is fresh and the age check alone keeps it. A second conversion
of the same destination, started in the same moments, could take it;
the cost is that run failing, never the owner's file (orchestrator,
12-01 00:22). Before the tags are carried the converter lets go of the
lock but keeps the part file open, not locked (fix-h2a2a). When carrying
the tags fails, the part file is removed only while the name still names
that file, as on every other failure; another file at the name is left.

Whatever the outcome, no part file is left behind (but for the second name of C-PLACE
that could not be taken away), and on any outcome other
than `Converted` or `TagsUpdated` the destination is exactly as it was.
Folders created at step 6 may remain.

## 4. Command line

### C-CLI

```
linuxbeectl convert --list-presets
linuxbeectl convert [--preset ID | --format F] [--bitrate K] [--quality Q]
                    [--level L] [--sample-rate HZ] [--bit-depth N] [--channels N]
                    (--output FILE | --out-dir DIR [--template T])
                    [--if-exists skip|overwrite|rename|update-tags]
                    [--no-tags] [--no-pictures] [--ffmpeg PATH] FILE...
```

- `--list-presets` prints one line per preset: id, a tab, name.
- Settings start from the first preset, or from `--preset ID`, or from
  `--format F`. `--format` starts from: bitrate 320 for mp3; quality 5 for
  ogg; bitrate 192 for opus and aac; nothing for the lossless formats.
  `--bitrate` selects bitrate control and `--quality` quality control. The
  number options then replace single settings.
- `--output FILE`: the destination, for exactly one input.
- `--out-dir DIR`: each input goes to DIR. Without `--template` the name is
  the input's name with the new extension. With `--template T` it is
  `buildRelativePath` (`docs/spec/paths.md`) of T over the input's
  `TrackFieldSource` (`docs/spec/track-fields.md`), with the default rules.
- **C-OWN: a run never writes onto one of its own inputs, nor onto
  the result of an earlier input**, whatever `--if-exists` says (the
  rule of B-DEST in convert-batch.md, which the window has). With
  `--out-dir`, every input is taken before any destination is chosen;
  a destination that is taken gets `_1` before its extension, or
  `_2`, and so on, the first that is free, and is then taken itself.
  A path is known by its real folder, so a folder named through a
  link is the same folder. Not for `--output`, which has one input
  (C-STEPS 3 refuses the source itself).
- One line per input on standard output, in order:
  `converted: INPUT -> OUTPUT`, `skipped: INPUT -> OUTPUT` or
  `tags updated: INPUT -> OUTPUT`.
- An input that fails prints `failed: INPUT: REASON` on standard error and
  the run goes on. REASON is `not found`, `not a music file`, `cancelled`,
  `missing tags: A, B` (P-MISSING), `the template leaves no file name`, or
  the job's `message`. Each warning prints as `warning: INPUT: TEXT` on
  standard error.
- Exit 0 when no input failed, 3 when any did.
- Usage mistakes exit 2 and convert nothing: no input; neither or both of
  `--output` and `--out-dir`; `--output` with several inputs; `--template`
  without `--out-dir`; `--preset` together with `--format`; an unknown
  preset, format or `--if-exists` word; a number option that is not a
  number; settings that fail C-VALID; a template that does not parse
  (`error at N: message`).

## Not in this version

- Several conversions at once. `convertFile` may be called from several
  threads; a queue with a thread limit comes with the convert dialog.
- Volume levelling ("permanently adjust volume" in W-CF) and ReplayGain.
- Replacing the source file, adding results to the library or inbox, and
  play-count handling: these belong to the dialog and the library.
- Encoders ffmpeg does not have, and user-defined command lines.
- Cue sheets and chapters.

## Open parity questions

| Rule | Question for someone with MusicBee |
|---|---|
| C-PRESETS | The names and the bitrates behind MusicBee's four encoding profiles for each format. |
| C-EXISTS | When the output exists and "skip and sync tags" is off, does MusicBee overwrite, rename or skip? linuxBee: skip. |
| C-TAGS | Does a converted file keep the source's ReplayGain tags? linuxBee: yes. |
| C-DEPTH | Does MusicBee keep 24-bit when converting FLAC to FLAC or ALAC? linuxBee: yes. |
