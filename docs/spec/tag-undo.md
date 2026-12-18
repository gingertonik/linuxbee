# Undo for tag changes

A tag change that turns out wrong can be taken back: the last one,
until the next one is made or the program closes. (The owner's ruling,
2026-11-16: one step; removed pictures are kept in a scratch folder so
that they come back too.)

This document is the contract for `src/core/tagundo/tagundo.h`. The
locked test `tests/locked/tst_tagundo.cpp` checks it. The class shows
nothing and asks nothing; the window's part is in tools-shell.md.

## Sources

| Tag | Source |
|---|---|
| UN-… | A linuxBee decision, on the owner's ruling above. |

## UN-RECORD: what is kept

One change of many files is `begin(name)`, one `write(path, changes,
writer)` for each file, and `end()`. `name` says what the change was
("Edit Tags", "Remove Tags").

`write` between a `begin` and its `end`:

1. reads the file as it is now. Picture data is read only when
   `changes.pictures` is set;
2. hands `path` and `changes` to the writer (an empty writer is
   `writeTags` with default options) and returns its result unchanged;
3. when that result is `Ok`, keeps for this file what each entry the
   change names held before: for every name in `changes.fields` and
   every key in `changes.other` its earlier values (an empty list when
   it was not there), and, when `changes.pictures` is set, the earlier
   pictures. Entries the change does not name are not kept: undo will
   not touch them.
   The second names go with their field: for every field the change
   names (Track# and Track Count as one, Disc# and Disc Count as one:
   tag-writing.md, W-NUMBERS), every `other` key the file had that the
   field is read from (R-CATALOGUE; R-OTHER shows it as `other`: a
   publisher's `TXXX` frame `PUBLISHER` beside its `TPUB`) is kept
   too, with its values, since the save takes it out (W-ONEHOME). (The
   undo audit's A3, 2026-11-18: it was lost.)

Nothing is kept for a result that is not `Ok` (`Unchanged` too: nothing
changed). A file that cannot be read before the write is not written:
the result is `Failed` with the problem `the earlier tags could not be
read`, and the writer is not called. The same holds when a picture
cannot be kept (step 5): `Failed`, `the earlier pictures could not be
kept`, and the writer is not called. A change that cannot be taken back
is not made behind the user's back.

4. A file written twice in one step keeps, for each entry, what it
   held before the first write that named it.
5. Pictures are kept as files in the scratch folder, one file for each
   different picture (the same cover in twelve tracks is one file), and
   not in memory. The folder is made when first needed.
   **On the disk first.** Each picture file made for a write is forced
   to the disk (`fsync`), and so is the scratch folder, before the list
   line is written and before the writer is called; with no list, before
   the writer. A picture, or the folder, that cannot be forced is a
   picture that cannot be kept. (The review of fix-undo-a5, N0: nothing
   but the list was forced, so a power cut after the save could leave
   the file without its cover and the cover's bytes nowhere.) These
   calls, and the list's, go through `undoIo().fsync`, which a locked
   test watches.
   A scratch folder the undo makes has the folder it is made in forced
   too, before the writer, so the folder's name is on the disk (with no
   list, nothing else forces it). A picture file that is there already
   with these very bytes, made by somebody else, is used and forced as
   one the undo made (the review of fix-undo-a5b, items 2 and 3).
   **The list.** With `setList(path)` given (the tools shell gives
   `kept.jsonl` in its run folder, beside the scratch folder; none is the
   default), before the writer is called for a file whose pictures were
   kept, the list gets one line for each of them, and is flushed to the
   disk (`fsync`): a JSON object with `path` (the file), `picture` (the
   name of the kept file in the scratch folder), `type`, `mime` and
   `description`. A file Undo puts back whose
   pictures were kept then gets a line `{"restored": path}`. So a run
   that is killed leaves, beside the covers, which file each came from
   (the undo audit's A5, 2026-11-18: 200 MB of covers, and no record).
   A list that cannot be written is a picture that cannot be kept: the
   result is `Failed`, `the earlier pictures could not be kept`, and
   the writer is not called. The list is never in the scratch folder,
   which holds pictures alone; the undo never removes it (the shell that
   owns the run folder does: tools-shell.md). The list is opened without
   following a link and without waiting (a FIFO there is refused, never
   waited on), must be a plain file, and is only appended to: a list
   that is a link, a FIFO or anything but a plain file cannot be
   written.
   A `restored` line that could not be written leaves the list saying
   that the file lacks its cover when it has it again. Whoever puts covers
   back from a list, by hand or by a later command, looks at the file
   first and gives a cover only to a file that has none (the review of
   fix-undo-a5, N5).
   A line whose picture is not in the scratch folder names a cover
   that was never kept: the line was written, the list could not then
   be forced, and the write was refused. Whoever reads the list passes
   such a line over (the review of fix-undo-a5b, item 4).

A `write` outside a `begin` and `end` writes and keeps nothing.

## UN-PUTBACK: what Undo writes

Each change `undo()` hands the writer is marked `putBack`
(tag-writing.md, W-INVALID), so that a second name UN-RECORD kept is
given its values back, and so is a key outside printable ASCII that
Remove Tags took out, or taken out where the file did not have it
before. Nothing else sets it: the tag editor, the tag
tools and `linuxbeectl` cannot give such a key a value. The field goes
under a name the change does not give back (W-SECONDNAME). A key whose entries UN-RECORD kept is not written by its values:
its entries are (UN-RAW).

## UN-WHOLE-TAG: an APEv2 tag and a RIFF INFO chunk come back whole

(The owner's ruling, 12-02: Remove Tags (All tags) is to take these out, after
Undo can keep and give them back in full.) Every write a step keeps for an MP3
keeps the file's APEv2 tag, and for a WAV its RIFF INFO chunk, by their bytes
as they were before the first write of the step to that file; a file with none
keeps "none". The put-back makes the file's APEv2 tag, or INFO chunk, exactly
those bytes: none where none was kept, and an INFO chunk back before the chunk
that followed it. A file that holds them already is not written for them. It
is done on the copy, before the copy replaces the file (WS-ORDER), so the file
is changed whole or not at all.

- The tag library rewrites an APEv2 tag on every save of an MP3 (it sorts the
  items): kept so, Undo gives it back byte for byte all the same.
- With these kept whole, the ID3v2 entries of an MP3 with an APEv2 tag and of a
  WAV with an INFO chunk are kept by name too (UN-RAW). A key the reader shows
  only from the APEv2 tag or the INFO chunk keeps "no entries" in the ID3v2 tag,
  so the put-back does not write it there.
- **REMOVE-WHOLE.** Remove Tags (All tags) takes these out (tag-writing.md,
  W-WHOLE-OUT), and its Undo is the put-back above. Before it, Remove all left
  them: the file kept showing their fields, and on a WAV whose only tag was its
  INFO chunk the save was `Ok` and changed nothing.
- Known and left: an APEv2 tag at the start of an MP3, a Lyrics3 block between
  the APEv2 and ID3v1 tags (the tag is then not found, and is kept as none;
  Remove all leaves it, and its fields still show).
  A second INFO chunk is refused at the first write (round 2).
- **UN-ID3V1.** Whether an MP3 had an ID3v1 tag before the step's first write to it
  is kept (the reader's tag kinds, R-TAGTYPES). The put-back gives that back: an
  ID3v1 tag holding the put-back values when the file had one, and none when it had
  none, whatever the Tags page says now (W-ID3V1-PREF). The tag's own bytes are not
  kept: it is written again from the values, as every save writes it.

**Round 2: a doubt is a refusal at the first write.** A file whose APEv2
tag or INFO chunk cannot be kept as it will be given back is refused when the
step's first write to it is asked, before anything is written: never found out
at Undo, after the change is made (the review of round 1: the change then
stayed, or Undo took out a tag the change left alone). Refused so:

- an APEv2 footer whose size reaches into the ID3v2 tag at the start;
- a LIST chunk that runs past the end of the file;
- more than one INFO chunk (Undo keeps one, and the second would be lost:
  x13);
- a tag or chunk larger than 64 MiB, or one that cannot be read.

A copy whose INFO chunk is as kept is not written for it, whatever its RIFF
size says.

**A file that had no ID3v2 tag has none after Undo** (w02). Where an MP3 had
no ID3v2 tag before the step but had an APEv2 tag, or a WAV had no ID3 chunk
but had an INFO chunk, the change makes one; the put-back takes it out, and
the file shows what its APEv2 tag or INFO chunk holds, as before. (Round 1 kept
"no entries" for the keys the reader showed from INFO, and left the rest of the
new ID3 chunk, which the reader then showed in place of INFO.)

**Round 3: an ID3v2 tag of no frame counts as none.** "Had no ID3v2 tag"
is judged by the tag's frames, not by its presence: the tag library reads an
empty or junk ID3 chunk, or a header of size 0, as an ID3v2 tag with no frame,
and such a file is put back as one with none (the review of round 2: y03, y04,
y05, y10). Its empty or junk ID3 chunk is not given back; it holds no value,
and a plain save replaces it as well. An INFO chunk whose follower was an ID3
chunk that is gone by the put-back goes at the end (y12; any other follower
gone is still refused). The put-back does not ask the copy's RIFF size before
it takes the ID3 chunk out; it writes it (y06, as for the INFO chunk).

**Round 4: what the first write accepts, every put-back gives back.** A
put-back works on the copy the tag library has just saved, not on the file the
first write looked at; no check of the copy's shape may refuse what the first
write accepted (the review of round 3: the RIFF size asked of the copy, the
third time). So:

- the RIFF size of the copy is written, never asked first (y06, u02, u03, u08);
- a WAV with an INFO chunk whose chunks do not run to its end (a truncated data
  chunk, x09; an odd last chunk with no pad byte, x10 and y02) is refused at the
  first write; the same file with no INFO chunk is saved as before;
- a file judged to have had no ID3v2 tag (its first tag holds no frame) with a
  real ID3v2 tag behind it (n07; v04, v09, v14, v15 for a WAV) is refused at the
  first write: Undo would take both out;
- an INFO chunk's follower gone from the copy is refused unless it was an ID3
  chunk (y12); the tag library's save takes out only ID3 and INFO chunks.

**Round 5: verify, do not predict.** Four rounds listed the shapes that
the put-back could not give back, and each review found one more: the tag
library walks a WAV otherwise than linuxBee does (it stops at a chunk ID with a
byte outside 32-127, reads a non-zero pad byte as the next chunk, reads ID3
only from `ID3 ` and `id3 `). So a first write whose step keeps an APEv2 tag
(MP3) or an INFO chunk (WAV) is made only when the Undo that would follow it
has been tried and has given back the file:

- when the save's copy is complete and before it replaces the file (WS-HOOK),
  the copy is copied to a spare name beside it and the put-back that Undo
  would write is saved over that spare (the pictures left out; they are in the
  ID3v2 tag, which is not compared);
- the trial must end Ok or Unchanged; the reader must show the fields the file
  showed before the step's first write; and nothing outside the tags may be
  lost (`lostOutsideTheTags`): a WAV keeps every chunk but INFO and the ID3
  chunks the tag library itself reads (asked of it), each as often as
  before and byte for byte, in any order, and its INFO chunk exactly; an MP3 keeps
  the bytes between its ID3v2 tag and its APEv2 and ID3v1 tags, and its APEv2
  tag exactly;
- otherwise the write is refused with words, the copy and the spare go, and
  the file is as it was. The spare goes in every case.

A difference of walks therefore ends in a refusal, never in a loss: the
comparison is linuxBee's, and a shape it cannot walk to its end is a loss to
it. Only the chunks the tag library itself reads as tags are left out of it,
asked of the library and not judged by name: a chunk named `Id3 `, or an `ID3 `
chunk behind one the library stops at, must come back. The rules of the
first write before this one stay, as plainer words for the shapes they name
(a chunk ID outside 32-127, an ID3 chunk in mixed case, refused as "a chunk of
the file is not one the tag library reads"). The trial runs at each write of a
step, against what the step keeps. It needs room beside the file for about
three more copies of it while it runs (the save's copy, the spare, and the
spare's own save). Measured by the review of round 5 on a 1 GB WAV, a Title
edit took 0.33 s against 0.01 s without the trial on btrfs, and 0.90 s against
0.25 s on tmpfs; a disk that does not clone files was not measured. It runs only where a whole tag is kept, and never when a caller hands
`TagUndo` a writer of its own.

**Outcome words (LOCK-WHOLE).** `TagUndo::Outcome::reasons` maps each file
in `failed` whose write gave words to the first of them (`Undo is not made:
...` among them); a file that failed with none has no entry.

**Round 6: in any order.** The tag library takes a WAV's `bext` and `iXML`
chunks out at every save and puts them back at the end: their bytes move and
none is lost, and `main` edits such files. Round 5 compared the chunks outside
the tags in order, and so refused every edit of an ordinary broadcast WAV
(`bext` or `iXML` before `data`). They are compared as a set now: each chunk of
the file before must be in the file after as many times, byte for byte,
wherever it stands. A chunk the tag library drops or writes back otherwise (a
second `bext`; an `iXML` holding a Latin-1 byte, which it re-encodes) is still
a loss, and the edit is refused; `main` loses those bytes at any save.

**LOCK-WHOLE: the order of the rest.** Only `bext` and `iXML` may move. The
other chunks outside the tags must stand in the file after in the order they
stood in the file before; otherwise the change is refused with
`the chunks outside the tags are not in their order`. (Round 6 accepted any
order, `fmt ` after `data` among them, when crafted; no writer reorders
today.) Each chunk of the file after is matched to one chunk before at most.

A refusal of the trial says why, beginning `the change is not made: `; where
the disk has less room than the file, it says `the disk is full`. The tag
editor and the tag tools show those words (tag-editor.md, E-SAVE step 4).

Undo checks its own copy the same way before its own swap: the fields, and
nothing lost outside the tags, against the file as it is then. A file changed
since the write in a way UN-SAME does not see (in place, its size and
modification time put back) is not written into when the Undo would lose what
it now holds: it is in `failed`, with the words `Undo is not made: ...`, and
stays kept. (The review of round 5 proposed the status-change time in UN-SAME
instead; that would turn a file marked read-only meanwhile, or moved away and
back, from `failed` or `restored` into `changed`, which UN-KEEP and UN-MOVED
rule otherwise.)

Known and left: a tag whose only frame the tag library drops (n03) counts as
none, and its bytes go at Undo; `main` loses the same bytes at any save.

## UN-RAW: the file's own entries come back

In ID3v2 too, a Rating change keeps the file's `TXXX:RATING` entries by name
(2g-rating-txxx): the save takes such a frame out where it is or would become
the Rating (tag-writing.md, W-RATING), and the put-back gives it back. The
`POPM` frames stay UN-RATING's. Where the file's entries cannot be kept by
name (since UN-WHOLE-TAG, an ID3v2 tag the reader cannot cover, such as an MP3
with only an ID3v1 tag), the
`TXXX:RATING` text is kept by its values, as `RATING` in `other`, and the
put-back writes it back so (rule (a), ruled 12-02; the review of round 1: 63 of
2,000 rated copies read unrated after Undo). Known and left: kept so, the
frames come back as one frame described `RATING` in capitals, holding their
values in order (`TXXX:rating` comes back as `TXXX:RATING`; two frames as one).

What a field shows can be read from several entries of the file, and
some of them the reader does not show: a second freeform BPM beside an
MPEG-4 `tmpo`, a Vorbis `DISCTOTAL` beside `TOTALDISCS`, the total in an
ID3 `TRCK` beside a `TXXX:TRACKTOTAL`, three lyrics frames in three
languages. Kept as values alone, such entries were lost by Undo, or came
back merged or under other names (the planner's measure on main
`487248d`, 2026-12-01: every such Undo said `restored`).

1. **What is kept.** For every field a change names, with its pair
   (Track# with Track Count, Disc# with Disc Count), and for every
   `other` key it names, `write` also keeps the file's **entries** that
   read into it, as the file has them before the first write that names
   it: each entry's name as stored, and its text values in order.
   - ID3v2: the frame ID; for `TXXX` its description; for `COMM` and
     `USLT` its language and description. In a list of people (`TIPL`,
     `TMCL`) each role is one entry, kept with its people.
   - MPEG-4: the item's name (an atom, or `----:mean:name`).
   - APEv2: the item's key, in its letters.
   - Vorbis comments: the field's name, and one entry for each value.

   **A field is kept by entries whole, or by values.** A key one of
   whose entries cannot be kept by its name (a kind of frame or item
   the put-back does not make again, such as an iTunes `GRP1`) is kept
   by values. Then every key of that field, with its pair's, is kept by
   values alone, as before UN-RAW, because Undo writes a field's value
   to one key of the field (its home, W-SECONDNAME), and a home put back
   by its entries would hold none of it (the review of
   fix-undo-whole-b: a `GRP1` Grouping beside no `TIT1` was lost by
   Undo, which said `restored`). The same holds for an `other` key on
   its own.
2. **What Undo writes.** For a key whose entries were kept, Undo takes
   out every entry that now reads into that key and writes the kept
   entries, by their names, **instead of** writing the key's values
   (tag-writing.md, W-PUTBACK-ENTRIES). The values of keys with no kept
   entry are written as before (UN-PUTBACK). So a name the writer would
   spell otherwise is never made, and W-RAW never refuses an Undo for it
   (the review of fix-m4a-raw, round 2, item 1: a shown `rawonly` beside
   a raw `RAWONLY` made Undo refuse the whole file, for ever).
   Undo takes out **only** the entries that read into a kept key: never
   every frame of the same frame ID (a lyrics frame of another language
   or description stays), and never every item of the tag.
3. **Raw items are not entries.** An MPEG-4 freeform item the reader
   does not show as text (R-RAW) is never kept as an entry and never
   taken out by Undo; it stays as it is, byte for byte.
4. **Unchanged.** An Undo whose values match what the file shows, but
   whose kept entries do not match the file's, is not an unchanged
   change (tag-writing.md, W-UNCHANGED): it is written.

**Known and left.** Undo promises the names of entries, how many there
are, and their text. It does not promise their order, text encodings,
frame flags, an MPEG-4 data atom's locale or type where the bytes of the
value are the same (a freeform item whose text is valid, saved with locale
0, or text beside a type-0 atom written back as type 1), an entry whose
text is empty (every save drops it, Undo included, as on main), the
letters of a role in a `TIPL` or `TMCL` list (the tag library gives the
role in capitals as it reads, and it is written back in small letters,
as on main; the role and its people come back), the letters of a Vorbis field's name (the format
defines its names as one name in any letters, and the tag library
upper-cases them when it reads), or, in an ID3v2.3 tag, a `TDRC` or
`TDOR` frame, which that version does not have: it is stored as `TYER`
or `TORY` holding the whole text, as on any save, and read back as the
same field. Not covered: Speex and Ogg FLAC files,
and an APEv2 or ID3v1 tag inside an MP3; for them Undo writes values as
before.

## UN-STEP: one step

There is at most one step. The first file kept in a new step forgets
the step before it, and removes that step's picture files. A step that
ends with no file kept (the user cancelled, or nothing changed) leaves
the earlier step as it was.

`canUndo()` is true when a step with at least one file is there and no
`begin` is open. `name()` is its name and `paths()` its files, in the
order first written.

`undo(writer)` hands each file, in that order, its kept entries as a
change, unless the file is no longer the one that was edited (UN-SAME:
it goes in `changed` and is not written). `Ok` and `Unchanged` put the
file in `restored`; anything else in `failed`. A file that was put
back leaves the step; a file that was not stays in it (UN-KEEP). With
no step, `undo` does nothing and the lists are empty. An undo is not
itself a step: there is no redo.

Undo writes the earlier values of the entries the change named. It does
not look at what tags the file holds now (it does look at whether it is
the same file: UN-SAME), and it does not bring back bytes:
a tag is written the way `writeTags` writes it (tag-writing.md). The
rating frames of an ID3v2 tag are the one thing brought back whole:
UN-RATING.

`changed()` is emitted whenever `canUndo()`, `name()` or `paths()` may
answer differently: at the `end()` of a step that kept a file, and after
an `undo()` that had a step. Not for a step that kept nothing.

When the object goes, the step is forgotten and its picture files are
removed. Only files this object made are ever removed from the scratch
folder; the folder itself is left.

## UN-RATING: the rating frames come back whole

(Found by the audit of undo, 2026-11-18. In an ID3v2 tag the rating is
one byte of a `POPM` frame. The frame also holds an address, which
says whose rating it is, and a play counter, and a file can have one
such frame for each player that rated it. Undo wrote a fresh frame
from the stars. So a play counter kept in a frame with no rating was
deleted; a frame taken out came back with no address and a counter of
0; a second player's frame did not come back; and a byte of 200 came
back as 196.)

When a change names Rating, or hands the rating frames itself
(`ratingFrames`; Remove Tags with "All tags" does, for every file with
an ID3v2 tag, rated or not: tagging-tools.md, G-REMOVE), and the file
has an ID3v2 tag (MP3, WAV):

- what is kept for the file (UN-RECORD 3) is also **every `POPM` frame
  as it was**: its address, its rating byte and its counter, in the
  order of the tag. A file with no such frame keeps "none". UN-RECORD
  4 holds: a file written twice keeps the frames it had before the
  first write that named Rating or handed frames;
- undo puts the file's `POPM` frames back as exactly those: as many,
  in that order, each with its address, byte and counter. Whatever
  `POPM` frames the file has by then go. A file that had none has
  none;
- that is so too when the file reads the same stars now as it did
  before the step, and its frames are not what they were: the result
  is `Ok`, not `Unchanged`;
- the frames travel in the change `undo` hands to the writer, so a
  caller's writer that passes the change on to `writeTags` brings
  them back (tag-writing.md, W-RATING, "the frames whole").

A change that neither names Rating nor hands frames keeps no frames,
and its undo does not touch them. (Before this was said, "All tags" on
a file whose first frame only counts plays named no Rating, took every
`POPM` frame out, and undo had kept none: found by the review of the
forward rating change.) In every other format the rating is a key like any
other, and UN-RECORD is all there is.

This is about undo only. What a rating change does to the frames is
W-RATING: the byte of the first frame, and the others stay. Undo is
still needed for the byte itself (200 reads as four stars and is
written as 196), and for a lone frame that was removed.

## UN-KEEP: a file that was not put back stays in the step

(Found by the audit of undo, 2026-11-18. Until then the step was
forgotten after an undo whatever the results. A file that could not be
written, on a full disk or marked read-only, could not be tried
again, and a cover removed from it, kept only for the undo, was
deleted.)

After `undo`:

- every file in `restored` has left the step;
- every file in `failed` and every file in `changed` is still in it,
  with all that was kept for it, its picture files too, and in the
  order it had;
- when no file is left, the step is forgotten and its picture files
  are removed, as before. While one is left, `canUndo()` is true,
  `name()` is the step's name and `paths()` are the files left.

The next `undo` hands on only the files left. It can be asked as often
as wanted; a file that fails again is kept again.

Nothing else about the one step changes. The first file kept in a new
step forgets what is left of this one, and its picture files; so does
the end of the object. `changed()` is emitted after every `undo` that
had a step.

## UN-SAME: only into the file that was edited

(Until 0.8.0 undo wrote by path alone. A file that was moved, and
another file given its old name, got the first file's earlier tags,
and was reported as put back.)

For each file of a step, what the file **is** is kept beside its path:
its device and inode, its size and its modification time, as they were
straight after the write that the step kept it for (after the last
such write, when it was written more than once in the step).

At `undo`, before anything is handed to the writer:

- nothing is at the path: the file goes to the writer as before, which
  fails, and it is in `failed`;
- something is at the path and it is that file, with that size and
  time: it is written;
- **something is at the path and it is not: it is not written, not
  read for writing, and is in `changed`.** That is another file under
  the old name, and it is also the same file saved again since by
  anything that is not this step. Undo does not know what it would be
  writing over.

`restored`, `changed` and `failed` each keep the step's order, and a
file is in exactly one.

**This takes something away.** Until 0.8.0, when another program had
saved the file since (another field, or the same one again), undo
still wrote the earlier values of the named entries over it. A save
makes a new file of the track, so a track saved since cannot be told
from another file under its name, and both are left alone now. Of the
two mistakes, leaving a change in place is the one that can be put
right by hand.

## UN-MOVED: following a move

`moved(oldToNew)` says that files have other paths now. Every file of
the step (the one being made too) whose path is a key gets the new
path. `changed()` is emitted when the answer of `paths()` changed.

A move within one disk leaves the file what it was. A move to another
disk is a copy and a removal, and the copy is another file to the
system: where the file at the new path has the size that was kept, it
is taken as the file (what it is, is taken again from there); where it
has not, nothing is taken, and UN-SAME will find it changed. The one
who calls `moved` is believed that far and no further.

Nothing follows a file that is moved without `moved` being called: by
hand, or by another program.

## UN-NOKEEP: made with no folder

(Stated here because the tools shell now leans on it; the code already
did this.)

A `TagUndo` made with an empty folder name keeps no picture, in no
place: an empty name is not the current folder. A change that would
need a picture kept is refused as in UN-RECORD (the file is not
written). Changes that need none are recorded and undone as usual.

## Not in this version

- More than one step; redo.
- Undo of the last change to the list of playing tracks, which
  MusicBee's Edit menu also has ("Edit Menu" on the MusicBee wiki:
  https://musicbee.fandom.com/wiki/Edit_Menu).
- Undo for a file move (the organiser), a conversion, or a delete (the
  trash is its undo).
- Saying every file that could not be put back, and why: the shell names
  the first one that gave words (tools-shell.md, TS-UNDO step 3).
- Looking at the tags themselves to tell whether an unnamed change
  since would be lost: any save since is a change.
- Keeping a step over a restart.
- The command line: `linuxbeectl` changes are not recorded.
