# Deleting files: the trash

How linuxBee takes a music file away from the disk. Used by the
command "Delete Files" (library-shell.md, SH-DELETE), by
`linuxbeectl trash`, and by the organiser for a file it replaces
(organise.md, O-REPLACED).

Decided by the owner (2026-11-16): a file the user deletes goes to the
desktop's trash, always after a question. There is no permanent delete
in the window and none on the command line.

## Sources

- MusicBee wiki, "General Preferences"
  (https://musicbee.fandom.com/wiki/General_Preferences), confirmations: "confirm
  permanent file deletion (using SHIFT delete)". The "Hotkeys" page
  (https://musicbee.fandom.com/wiki/Hotkeys) says instead that Shift+Delete sends the files "to the
  Recycle Bin". The wiki disagrees with itself; linuxBee's moves to the
  trash (see "Differences").
- MusicBee wiki, "File Organization"
  (https://musicbee.fandom.com/wiki/File_Organization): "replaced files will be moved to
  the Recycle Bin".
- The freedesktop.org Trash specification, for where a trashed file and
  its record go.

Checked again on 2026-11-20. Each wiki page, the MusicBee version it says it
describes, and when it was last edited: "General Preferences" (3.0.5903;
2016-10-23); "File Organization" (3.0.5993; 2019-12-18).

## FD-TRASH: files to the trash

`moveFilesToTrash(paths)` in `files/trash.h` gives one outcome for each
different path, in the order first given. A path is made absolute and
clean first; an empty path is no path; a path given again, however it
is spelt, is not looked at again.

For each path, in this order:

| The path is | Outcome | |
|---|---|---|
| a symbolic link, whatever it points at, or at nothing | `Refused`, reason `a link` | the link and its target are left |
| not there because a name in its path is not valid UTF-8 (NM-UTF8) | `Refused`, reason `its name is not valid UTF-8`, or `the name of a folder in its path is not valid UTF-8` | it is left as it is |
| not there | `NotThere` | no trash entry is made |
| a folder | `Refused`, reason `a folder` | nothing in it is touched |
| anything else that is not a regular file (a pipe, a device) | `Refused`, reason `not a regular file` | it is not opened |
| a regular file in a trash (FD-INTRASH) | `Refused`, reason `it is in the trash already` | it is not handed to the trash; nothing in any trash changes |
| a regular file | sent to the trash: `Trashed`, with `pathInTrash`; or `Failed`, reason `the trash did not take it` | |

A file is never opened or read to decide this.

**To the trash, or nowhere.** A file the trash does not take stays
where it is, byte for byte. Nothing here removes a file in any other
way, and nothing here removes a folder: a folder that is empty
afterwards stays.

`sendToTrash(path, &pathInTrash)` is the one place a file is handed to
the trash. It makes the trash folders of the user's data folder
(`Trash/files`, `Trash/info` under `XDG_DATA_HOME`) when they are
missing, as a file manager does, and answers false when it cannot. The
file keeps its name in the trash (the desktop adds a number when the
name is taken), and its record names the path it came from, so that
restoring it puts it back.

A refusal or a failure does not stop the rest.

## FD-INTRASH: a file already in a trash

**Why:** the desktop library, asked to send a file that is already in its trash's `files` folder,
"moves" it onto itself. It said it went (`trashed: X -> X`), and the file was found under another name.
Its record still named the old name, so restore was broken, and the tidy (FD-TIDY) took the record
away after its age, leaving a file with no record. (Audit of 2026-12-16, F1, reproduced on btrfs.)

**When a file is in a trash:** its real folder (the folder's canonical path, as FD-SEND finds it), or
any folder above that one, is the same folder as one of the trashes a file in that folder can go to.
Those trashes are:
- the data folder's `Trash`;
- the disk's `TOP/.Trash/UID`;
- the disk's `TOP/.Trash-UID`.

"The same folder" means the same device and file number, never the same text. So the rule covers:
- a file in `files`;
- a file in a folder that was trashed whole;
- a record in `info`;
- each of these reached through a linked folder or a path with `.` or `..` in it.

A folder that is only named like a trash (`Music/Trash/files`) is not a trash.

**What happens to such a file:**
- **`moveFilesToTrash` refuses it:** `Refused`, reason `it is in the trash already`. The check comes
  after the checks for a link, a missing file, a folder and a file that is not regular, and before the
  file's folder is checked for writing.
- **`sendToTrashWith`**, the one helper every caller shares (the organiser's replaced file included),
  answers `NotTaken` without asking the mover, and `pathInTrash` is not written.
- **Nothing in any trash changes:** no file, no name and no record.

**FD-STAYED is not touched.** It still refuses the source's own name. It is now reached only when a
mover names a place for a file that is not in a trash.

## FD-NAMES: names the trash cannot take

A trash record is the file's name and `.trashinfo`, and a name in a
folder is at most 255 bytes. So (fix-c1; Trash F5 of the audit):

- A file whose name is more than 245 bytes is never handed to the
  trash. It is `Failed`, with the reason `the name is too long for the
  trash: N bytes, and the trash takes names of up to 245`, and stays
  where it is, byte for byte.
- When the trash does not take a file, and a trash it could go to
  holds a file or a record of its name already, the reason is `a file
  of this name is in the trash already, and the trash could not give
  this one a name of its own` (the desktop adds a number to the name,
  which may then be too long).

### NM-UTF8: a name that is not UTF-8

linuxBee reads every name as UTF-8. A file or folder whose name is not
valid UTF-8 is read with a stand-in letter (U+FFFD) for each byte that
is not, and so linuxBee cannot reach it by that name: it would say
"not there" or "not found" of a file that is there (Trash F4, Convert
F8). So, for a path at which nothing is: the first name of the path
that is not there is looked for in the folder above it, by its bytes.
When that folder holds an entry whose name is not valid UTF-8 and that
reads as that name, the path is said to be one whose name is not
valid UTF-8 (`its name is not valid UTF-8`, or for a folder of the path
`the name of a folder in its path is not valid UTF-8`), and nothing is
done to it. Nothing is opened to decide this but that folder. A name whose last letter is cut
off at its end is not valid UTF-8 (fix-u1).

### NM-SHOWN: a path as it is said

A path that linuxBee says to a person from what it found on the disk
(the lists of a scan's sweep, of the start's sweeps, of the trash
tidy; on the command line, in the status bar and in the tooltips) is
written from its bytes by one rule (2g): where the bytes are valid
UTF-8 (RFC 3629: no overlong form, no surrogate, nothing above
U+10FFFF) they are read as such; each byte that does not begin a valid
character there is written `\x` and two capital hex digits, and the
reading goes on at the next byte. So `caf\xE9.mp3` and `caf\xE8.mp3`
are two lines (before, both read `caf\uFFFD.mp3`), and a letter cut
off at the end is written byte by byte (`trunc\xE2\x82`).
`files/names.h`, `shownPath`.

Such a list is **ascending** as the texts said compare (`QString`, by
UTF-16 code units). That is not the order of the bytes: `\xE9.mp3`
comes before `b.mp3`. Known and left: a valid name that holds the text
`\x` and two hex digits is said as the name whose byte it would stand
for; the text said is for reading, and nothing acts on a path by it.

## FD-TAKEN: a name in the trash with no record

(Found by the write-path audit, part 6, 2026-11-18. The desktop
library knows which names are taken by the records in `info` alone. A
file in `files` with no record, left by another tool or after its
record was removed by hand, was replaced by a new file of the same
name, and was gone: the one way this command destroyed a file.)

Before a file is handed to the library, each trash it can go to is
looked at: the one of the data folder, and on the file's own disk
`.Trash/UID` and `.Trash-UID` at the top. Where `files` has something
of the file's name (a file, a link, a folder) and `info` has no record
for it, **the name is held**: an empty record is made for it, new
(never one that is there), for as long as the library works. The
library then gives the file another name, as it does for any name
that is taken.

- When the library is done, whatever it answered, each record made
  here is taken away again, while it is still the empty file made
  here. The file that had no record has none afterwards, and not a
  byte of it changed.
- **When a name cannot be held** (`info` cannot be written), the file
  is not handed over: it stays where it is, and the answer is that the
  trash did not take it.
- The thing in `files` that is the file being sent itself (FD-STAYED's
  case) is not held against.

Known and left: a program killed between the two steps leaves an
empty record for a file that had none. Another tool that puts a file
of that name into the trash in that same moment is not guarded
against.

**How the other disk is held.** No test in a temporary folder reaches a
second disk. `tools/second-disk-trash.sh BUILD-FOLDER` does: in a user
name space of its own it mounts a memory disk, makes each kind of
trash on it (`.Trash-UID`; `.Trash/UID`; a `.Trash` the library
passes over), and runs `linuxbeectl trash`. It also holds that a
record another program made is never removed, with the other
program's step put in the middle of the command by the debugger. The
gate runs it as `tests/locked/cli_trash_seconddisk.sh`. Where a user
name space is refused it prints `SKIPPED:` and answers 77, and so it
does when any one of its probes was skipped and none failed; ctest
shows that as a test skipped, not passed. A run that says so has not
held this rule. It answers 0 only when everything was tried. The gate
names each test that was skipped among its last lines.

A probe counts only when the command was stopped at the call the probe
waits for. A command that ended, could not be started, was killed, or
got a signal was not stopped there: the debugger hands every signal on
to the command and does not halt at one. The script tries each of
these on itself in every run, and a failure there fails the run.

## FD-SEND: "it went" is said only when it went

The desktop library's own answer is not enough: it has said "moved"
for a file that stayed (a folder that cannot be written: the trash got
a second name for the file and the first could not be taken away), and
it has written a wrong `Path` for a file reached through a linked
folder on another disk. So `sendToTrash`, which is what both the
delete and the organiser call:

1. answers false, and tries nothing, when the folder the file is in
   cannot be written or cannot be found;
2. hands the file over by the real path of its folder (every link in
   the folder's path resolved) and the file's name, so the trash record
   names where the file really was;
3. answers true only when, afterwards, nothing is at the path any
   more. A file that is still there was not moved, whatever was said:
   the answer is false. Nothing is removed to make it true.

In `moveFilesToTrash` a file whose folder cannot be written is
`Failed` with the reason `its folder cannot be written`; any other
false is `Failed` with `the trash did not take it`. The outcome's
`path` stays the path as it was given (clean and absolute), links in
it and all, so that the caller knows which of its files is meant.

## FD-STAYED: "moved", and the file stayed

Rule 3 of FD-SEND is for the folders rule 1 cannot judge (a network
folder above all). When it strikes, the answer is `StillThere`, and in
`moveFilesToTrash` the outcome is `Failed` with the reason
`the file is still in its place` (not `the trash did not take it`,
which is then untrue).

The trash may then hold a second name for the very same file, with a
record; a later Restore of it would collide with the file. So, and
only then:

- if the place the library named lies inside this trash's `files`
  folder (after `..` and links are resolved), is not a link, and is
  the same file as the one at the path (same device and same file
  number), that name is taken away, and with it its record,
  `info/<that name>.trashinfo`;
- anything else is left: a copy is another file and not this
  program's to remove, and nothing outside the trash is ever touched.

**This trash's own folders.** `files` and `info` are entries of the
trash folder itself, and each must be a real folder there, not a
link: a link leads out of the trash. When either is a link, nothing
is removed, the second name neither. The trash folder, or a folder
above it, may be a link (a home on another disk): what counts is
the folder it leads to. "Inside `files`" means that the folder of
the place the library named is that very `files` folder (the same
device and file number), however the place is spelt.

The name of the file that was to be deleted is never removed: a file
that is itself in this trash's `files` folder is its own "second
name", and the only one it has.

Taking a second name away loses nothing: the file keeps its first.
This is the one place the program removes a name, and it is never the
name the user knows the file by.

A path that is empty, ends in `/`, or names a folder is never handed
over: `NotTaken`, and nothing is tried.

`sendToTrashWith(path, pathInTrash, mover)` and
`moveFilesToTrashWith(paths, mover)` take what stands in for the
desktop library (an empty one is the library); `sendToTrash` and
`moveFilesToTrash` are these with the library. `pathInTrash` is
written for `Went` only.

## FD-TIDY: the trash is tidied before files are sent

Moving files to the trash (the CLI's `trash`, and Delete Files) first
tidies each trash the regular files given would go to: the data
folder's own when a file is on its disk, else the two of the file's
disk (fix-h2b; Trash F6 of the audit, and the orchestrator's rules of
11-23 09:11 and 09:14). A kill inside the desktop library's mover can
leave a file with no record, or a record with no file.

The rules, in the owner's real trash:

- A record whose file is there is never removed. An empty one is kept
  too, and its file is named as one with no usable record.
- No file is ever removed. A file with no record is named, and not
  touched (FD-TAKEN still keeps its name while we send).
- A record with no file is removed only when its last change is more
  than 10 minutes old: the freedesktop trash writes the record first,
  so a younger one may be another program's, mid-trash. A record with
  another name too (its link count is above 1) is not removed, since
  that name would go; it is not said (2g).
  `LINUXBEE_LEFTOVER_AGE` names another age in seconds, for the tests.

Only the trash's own `files` and `info` are looked in, and neither is
gone into through a link. Only regular files in `info` whose names end
`.trashinfo` (and are more than that) are records; nothing else there is
judged. A send of nothing (no regular file given) tidies nothing.

The paths FD-TIDY names (files with no record, or an empty one) are
said as NM-SHOWN (2g).

### FD-TIDY-ROOT: which trash at a disk's top is tidied

(fix-h2a2e: the owner checks are locked by a test that runs itself
under `unshare --map-auto --map-root-user`, where it may give a folder
to another uid; where that cannot map ids the rows are skipped and say
so. A trash with no `files` folder is not judged: no record in it is
said to have no file.)

The tidy goes into a trash at the top of a disk only where the
freedesktop trash spec lets a program use it (H2b's review, note 3; the
orchestrator's probes of 12-01 00:09). Each step is opened from the one
before, never following a link:

- `$top/.Trash` must be a folder, not a link, with the sticky bit; then
  `$top/.Trash/$uid` must be a folder, not a link, owned by the user.
- `$top/.Trash-$uid` must be a folder, not a link, owned by the user.

A trash that fails is not tidied at all, and nothing in it or in the
folder a link leads to is touched or said. The data folder's own trash
is opened as before.

### FD-TIDY-SPARE: the half-made records linuxBee left

A record rewrite (organise.md, O-RECORD) writes its spare in `info`
under `.lbrec-` and six letters or digits, held while it is written
(tag-safe-save.md, NM-SCRATCH-HOLD). A kill leaves it there. The tidy
removes such a file in the `info` of a trash it tidies, and nowhere
else (not in `files`), when all of these hold: the name is exactly that
shape; it is a regular file, not a link; its last change (ctime) is
older than the age (`LINUXBEE_LEFTOVER_AGE`), looked at before the lock is asked for
(the file is opened, not following a link, to look); the lock is not refused (a refusal or any failure: it stays, and
is not said, since it holds a copy of a record and never a file); and
the name still names the file held; and the file held has no other
name (its link count is 1: 2g, a spare with a second name stays and is
not said). It is removed while held. Each one
removed is said (fix-h2a2b).

What was done and found is said once, after the outcomes: on the CLI
(FD-CLI) as

```
removed N trash records with no file
N files in the trash have no record:
  PATH
N files in the trash have an empty record:
  PATH
removed N half-made trash records linuxBee had left:
  PATH
```

(`removed 1 trash record with no file`, `1 file in the trash has no
record:`, `1 file in the trash has an empty record:`, `removed 1
half-made trash record linuxBee had left:` for one; a part with
nothing in it is not said). The exit status does not change. The
window says it in the Delete Files line (library-shell.md, SH-DELETE).

## FD-CLI

```
linuxbeectl trash FILE...
```

One line for each outcome, in order, on standard output:

```
trashed: PATH -> PATH-IN-TRASH
not there: PATH
refused: PATH: REASON
failed: PATH: REASON
```

Exit 0 when every file went to the trash, 3 when at least one did not,
2 for a usage mistake (no file, or an option: there are none), with
`usage: linuxbeectl trash FILE...` on standard error.

## Differences from MusicBee

- One page of the MusicBee wiki calls Shift+Delete a permanent
  deletion, another says it sends the files to the Recycle Bin; its
  confirmations can be switched off. Here Shift+Del moves to the
  trash, and always asks.

## Not in this version

- Deleting from a playlist view with the choice "remove from the
  playlist or delete the file".
- Emptying or looking into the trash.
- Undo: the trash is the way back.

## Open parity questions

| Rule | Question |
|---|---|
| FD-TRASH | Whether MusicBee refuses links, and what it does with a file that is playing. |
