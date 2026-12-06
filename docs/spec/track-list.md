# The track list

The middle of the window: a list of tracks in columns, sorted, narrowed
by a search box, with a line under it saying how much is shown.

This document is the contract for `src/core/sort/fieldsort.h`,
`src/ui/tracklist/tracklistmodel.h` and
`src/ui/tracklist/tracklistpage.h`. The locked tests
`tests/locked/tst_fieldsort.cpp` and `tests/locked/tst_ui_tracklist.cpp`
check it.

The list is given tracks and shows them. Where they come from (the
library, a playlist, the inbox) and what a double-click does are other
plans' business.

## Sources

| Tag | Source |
|---|---|
| W-MP | MusicBee wiki, "Tracks View" and "Main Panel Views" (track views, the header, the search box): https://musicbee.fandom.com/wiki/Tracks_View , https://musicbee.fandom.com/wiki/Main_Panel_Views |
| W-SORT | MusicBee wiki, "Sorting & Grouping" ("ignore words"): https://musicbee.fandom.com/wiki/Sorting_%26_Grouping |
| T-… | A linuxBee decision. |
| W-SB | MusicBee wiki, "Status Bar": https://musicbee.fandom.com/wiki/Status_Bar |

Read on 2026-11-13. What MusicBee documents: a track view with columns
the user chooses, sorting by clicking a header, a search box that narrows
the list as the user types, a summary of count, size and length in the
status bar, and a preference listing words (by default "The") that are
ignored at the start of a name when sorting. How it compares two values
exactly is not documented.

Checked again on 2026-11-20. Each wiki page, the MusicBee version it says it
describes, and when it was last edited: "Tracks View" (3.0.6006;
2020-06-26); "Main Panel Views" (3.0.5913; 2023-09-02); "Sorting & Grouping"
(3.0.5976; 2016-05-13).

## 1. Order (core)

### T-KIND

A field is compared as a number, a length, a size, or text.

| Kind | Fields |
|---|---|
| Number | Track#, Disc#, Track Count, Disc Count, BPM, Play Count, Skip Count, Bitrate, Sample Rate, Channels, Rating |
| Duration | Time |
| Size | Size |
| Text | every other name, known or not |

Names are matched without regard to case. Year and the date fields are
text: `yyyy` and ISO 8601 dates sort correctly as text.

### T-COMPARE

(The order of two values in a column. templates.md has a rule of the
same name, for a condition in a template; they are told apart by the
document.)

`compareFieldValues(field, a, b, options)` is negative when `a` comes
first, positive when `b` does, and 0 when neither does. It is a proper
ordering: comparing the other way round gives the opposite sign.

**Number.** The value is the number the text starts with (`3/12` is 3,
`320k` is 320, `120.5` is 120.5; a leading minus counts). Smaller first.
A value that does not start with a number comes after every number, and
two such values tie.

**Duration.** `m:ss` or `h:mm:ss`, compared as seconds. Anything else is
treated as a number, and what is not a number comes last.

**Size.** A number and a unit, `KB`, `MB`, `GB` or `TB` in steps of 1024
(no unit: bytes), compared as bytes. Anything else comes last.

**Text.**

1. Both values are folded as for search (`foldForSearch`: lower case,
   accents removed) and trimmed.
2. For Title, Artist, Album, Album Artist and Display Artist only (names
   ignoring case): if a value then starts with one of `options.ignoreWords`
   (folded the same way) followed by a space and something more, that word
   and the space are dropped. One word only: "The The" sorts as "the". By
   default the list is "The". W-SORT: the words are "ignored when sorting
   by title, artist, or album"; that Album Artist and Display Artist count
   as the artist is linuxBee's own reading. Every other text field sorts as
   it is written.
3. A blank value comes after every value that is not blank.
4. Otherwise the values are compared left to right. A run of digits in
   both at the same place is compared as a number of any length, leading
   zeros ignored (`Track 2` before `Track 10`; `Part 007` ties with
   `Part 7`). Other characters are compared by their code. A value that is
   the start of the other comes first.

No locale is consulted: the order is the same on every machine.

### T-PREPARED

Putting many values in order compares each of them many times, and
the dear part of T-COMPARE (finding the kind, folding, dropping an
ignore word, reading a number) depends on one value only. So it can be
done once:

- `prepareFieldValue(field, value, options)` gives a `PreparedValue`.
  Its member `blank` says whether the value, trimmed, is empty.
- `comparePrepared(a, b)`, for two values prepared with the same field
  and options, has the sign of `compareFieldValues(field, a, b,
  options)`, for every pair of values. It folds nothing.

Whatever sorts tracks or names prepares each value once and compares
prepared values: the model's order (T-MODEL), the order of the album
view (album-view.md, AV-ORDER) and the browser's list
(artist-browser.md). Sorting N tracks by K keys prepares at most N x K
values and calls `compareFieldValues` not once.

Two counters make that checkable, for a test and for a person timing
the program; nothing decides anything by them. Each counts for the
whole process since it started: `fieldValuesPrepared()`, the calls of
`prepareFieldValue`; `fieldValueComparisons()`, the calls of
`compareFieldValues`. `comparePrepared` adds to neither, and
`compareFieldValues` does not add to the first.

### T-SUMMARY

`formatTrackSummary(count, bytes, ms)` gives `COUNT tracks, SIZE, TIME`:

- the count with a comma between thousands, and `track` for exactly one;
- the size in MB to one decimal below 1 GB (1,073,741,824 bytes), in GB
  to one decimal from there;
- the time as `h:mm:ss`, and as `Nd hh:mm:ss` from one day up.

MusicBee's status bar gives the size in KB, MB or GB, and a click on it
switches the time between hours, minutes and seconds and a decimal
(W-SB). Here there is no KB step and no switch: a difference, recorded
(2026-11-20).

Negative input counts as 0: `0 tracks, 0.0 MB, 0:00:00`.

## 2. The model

### T-MODEL

`TrackListModel` is a flat table: one row per track shown, one column per
field name in `columns()`.

**Columns.** By default Track#, Title, Artist, Album, Year, Genre, Rating,
Time. `setColumns` takes any field names; it refuses an empty list, a
blank name, and a name given twice (in any case), changing nothing. A cell
shows what `LibraryFieldSource` gives for the field, and is empty when the
track has no value or the field does not exist. One column shows a sign
for its value: Love shows `♥` for `L` and `⊘` for `B`. Sorting and the
search box go by the value, not the sign. The header shows the field
name.

**Kept between changes.** A keystroke in the search box must cost a
look at each track and no more. So the model keeps two things:

- the order of all its tracks by the sort keys, worked out when the
  tracks or the keys change (`setTracks`, `upsertTracks`,
  `removeTracks`, `setSortFields`, `sort`, `setGivenOrder`). `setFilter`
  does not sort and prepares no value (T-PREPARED): the rows shown are
  the kept order with the tracks the filter refuses left out;
- one `SearchCache` (search.md, S-CACHE) for each track, emptied when
  that track is replaced and dropped when it is removed or all tracks
  are set anew. A second filter over the same tracks folds only values
  the first did not need.

**Prepared ahead.** The first keystroke would otherwise fold every
value of every track (29 fields, S-FIELDS: about 120 ms in Release for
17,000 tracks, measured 2026-11-20). So after tracks are given or
replaced (`setTracks`, `upsertTracks`) the model makes each track's
search value (`prepareSearch`, S-CACHE, for the default fields) while the
event loop is idle: in pieces of at most 256 tracks, one piece for each
pass of a zero-time timer, so the window keeps answering. Nothing is
folded ahead inside `setTracks`, `upsertTracks`, `removeTracks` or
`setFilter` themselves (they fold what the filter in force needs, as
before, and no more). A filter set before the pieces are done answers
as it would have, and each value is still folded once in all. Folding
ahead changes no row and sends no signal. `searchPrepared()` is true when
every track's value is made. The cost: every track's folded values are
held from the start rather than from the first keystroke (about 23 MB of
text for 17,000 tracks).

**Accents.** `searchIgnoresAccents()` is true by default (S-FOLD).
`setSearchIgnoresAccents(on)` with the value it has does nothing. With the
other value it folds nothing inside the call and leaves the rows as they
are; every track is folded again the new way in the pieces of "Prepared
ahead" (never the whole list in one pass of the event loop), and when the
last piece is done the rows are worked out again for the filter in force,
folding nothing more (no filter: no rows to work out, no signal). A filter
set in between answers the new way. `setFilter` changes nothing only for a
query alike (`==`, S-CANONICAL) to the one in force.

**T-ROWS: one track, one row.** A change of a few tracks must not cost
the whole list. So the model also keeps, for each track, the values of
the sort keys in force, prepared (T-PREPARED), and:

- `upsertTracks` of up to 50 tracks and `removeTracks` of up to 50 ids
  do not reset the model. For each track named, in the order named:
  a track that was shown and is shown in the same row: `dataChanged`
  for that row, first column to last; shown before and after in another
  row: `rowsMoved` for that one row (so that a selection goes with it),
  then `dataChanged` for it; shown only after: `rowsInserted`; shown
  only before: `rowsRemoved`; shown neither before nor after: no signal
  about rows. A track is shown when the filter accepts it as it is now.
- With more than 50 the model does not reset either: a reset makes a
  view forget where it was scrolled to, and a scan stores its files in
  parts of 200. It announces one change of layout
  (`layoutAboutToBeChanged`, then `layoutChanged`) and no rows. Every
  persistent index is moved to the row its track has afterwards, in the
  column it had, or made invalid when its track is no longer shown; so
  a selection and a current row stay with their tracks.
  (Not locked, and wanted: the tracks named are sorted among
  themselves and merged into the order kept; the whole list is not
  sorted again.)
- Either way `upsertTracks` prepares values for the tracks named and
  for no other: at most K x the number of sort keys for K tracks.
  `removeTracks` prepares none. Neither calls `compareFieldValues`.
- After the call the rows, the cells, `rowOf`, `totalCount` and the
  summary are those of a model that was given the same tracks afresh.
- In the given order (T-GIVEN) a replaced track keeps its place, a new
  one goes to the end, and nothing is prepared.
- `summaryChanged` is emitted once for each call that changed anything.

**Roles.** `Qt::DisplayRole` the text; `Qt::ToolTipRole` the file's path;
`Qt::TextAlignmentRole` right for number, duration and size columns and
left for text, vertically centred, for cells and headers alike;
`TrackIdRole` the track's id; `MissingRole` whether its file was missing
at the last scan. Nothing is editable in place.

**Order.** `sortFields()` is a list of field names, the weightiest first;
`-` in front of a name means descending. By default Album Artist, Album,
Disc#, Track#, Title. Each key compares by T-COMPARE, except that a blank
value comes last in both directions. Tracks that tie on every key are in
order of path. With no keys the list is in order of path.

`sort(column, order)`, which is what a click on a header does, makes that
column's field the first key and puts the default keys after it, leaving
out the field itself. A column that does not exist is ignored.

**The order given (T-GIVEN).** `setGivenOrder(true)` shows the tracks in
the order they were given instead of sorting them: the order of the last
`setTracks`, a track that `upsertTracks` adds going to the end and one it
replaces keeping its place. The filter narrows as before and the order
stays. `sortFields()` is kept and may be set; it decides nothing until
the given order is switched off, and then the list is sorted by it
again. Switching it on again shows the order given, which is still
known. `sort(column, order)` switches the given order off and sorts,
also when the keys come out the same as they were. `givenOrder()` is
false for a new model. Changing it resets the model once; setting what
it already is does nothing. It is not stored: `save` and `load` neither
write nor change it.

**Filter.** `setFilter(query)` shows only the tracks the search matches
(the search plan's `SearchQuery`, against `LibraryFieldSource`). The empty
query shows everything. `totalCount()` is the number before the filter.

**Changes.** `setTracks` replaces everything. `upsertTracks` adds tracks
and replaces those whose id is already there. `removeTracks` takes ids
away; unknown ids are ignored. After each, the order and the filter still
hold.

**Summary.** `summary()` is T-SUMMARY over the rows shown.
`summaryChanged()` is emitted when the tracks or the filter changed; not
for a call that changed nothing.

**Stored.** `save(settings, group)` writes `columns` and `sort` as string
lists under the group; `load` reads them back. Columns that are missing
or unusable give the default columns; a missing `sort` gives the default
order. Each list on screen uses its own group.

### T-REUSE: the same list again is not sorted again

(G3-1b. The probe of the view switch at 17,000 rows: the model's sort,
its keys prepared and the tracks put in order, was about 41 ms of every
switch.)

The model keeps, for each list given to `setTracks` that somebody else
still holds (round 2; at most the 16 most recently used),
that very list (held, so it cannot change; a list that only compares
equal is another list), the sort in force (`sortFields` and the given
order) and what the sort made of it: each track's prepared keys and the
order. Given one of those lists again under the same sort, it prepares
no key and sorts nothing: it takes the keys and the order kept, and the
filter is applied as always. Otherwise it prepares and sorts as before
and keeps the result. A kept list that only the model holds can never be
given again, so it goes: at each `setTracks`, and at `letGoUnheld()`,
which the shell calls where it lets its own kept lists go (a library
change, and a section read again), so that their tracks and keys are
freed there and not inside a later switch (round 2; the review of G3-1b:
the model held 358 MB against `main`'s 183 after six Music lists made by
writes, and freed its oldest list inside a switch, 23 to 27 ms over
`main`). `keptLists()` is how many it keeps now.

**Search values** (G3-2; the probe at 17,000 rows: a first key at once
after a switch took 98 ms, 3.6 ms once the search values were made).
What "Prepared ahead" made for a list while it was on show goes with
the list's kept entry when another list is given, and comes back with
it: the first key after a switch back folds nothing that was made
before. A value made another way of folding than the one now in force
is made again, in the pieces of "Prepared ahead". A list that changed
on show (a track replaced, added or removed) is no longer the list
given, and nothing made for it is kept.

Round 2 (the review of G3-2: memory 713 MB against `main`'s 456 with five
sections searched, and the window's own write 140 ms against 103,
freeing the kept values inside it):
- **What is kept** is what "Prepared ahead" makes, each track's joined
  value with the way and the fields it was made for, and not the folds
  of single fields. A term naming a field (`title:`) after a switch back
  folds that field when asked, as on a first visit.
- **Only the very list kept** takes its values back. Another list of the
  same size (a section read again after an edit is one) takes none.
- **Whole entries let go are freed later** (round 3; the review of round
  2: the window's own write with five sections kept took 112 ms against
  `main`'s 103, the kept track lists still freed inside it). When a list
  is let go (`letGoUnheld()`, and a list past the 16), its whole kept
  entry (the tracks, their keys, the order and the values, whether it
  has values or not) is set aside, not copied, and freed one entry a
  turn of the event loop, never inside the call: a write lets every kept
  section go, and its own time is not to grow by the freeing.
  `searchListsWaitingToGo()` is how many entries wait.
- **No freeing on a key** (round 3). Nothing is freed within 250 ms of a
  key (`setFilter`): a turn that frees an entry (about 23 ms for a list
  of 17,000 tracks) never carries a key; the freeing waits for a pause
  in the typing.
- **The window runs from the end of a key's work** as well as from its
  start (the lock package; the review of round 4: the first key after a
  switch to a section read again took 322 ms against `main`'s 258 during
  sustained typing, its own work outlasting the window, so ordinary
  frees landed in it). Only the bound below frees sooner.
- **An entry is freed a slice at a time** (FREE-SLICES; the G3-LOCK
  diagnostic: a whole entry of 17,000 tracks took 28 to 39 ms to free in
  one turn, and under steady typing the bound below put that turn on
  ordinary keys, three of which went over 50 ms). A turn that frees frees
  at most 500 tracks of the first waiting entry, with their keys and
  search values; the entry waits until nothing of it is left. (Round 2,
  the review of round 1: slices of 2,000 gave an ordinary key of 54.7 ms,
  the count bound below freeing one in each of its 4 turns. So a key's 4
  turns together free at most 2,000 tracks.)
  `tracksWaitingToGo()` is how many tracks the waiting entries still
  hold. A list somebody else still holds is let go whole: that frees
  none of it and copies none of it.
- **The hold is bounded** (round 4; the review of round 3: with keys
  coming steadily, 263 entries waited after two minutes). When more than
  4 entries wait, or freeing has been held back for 2 s, one entry is
  freed from the next turn on, a slice a turn, inside the quiet window
  too (the orchestrator's ruling of 12-06). The hold ends only when that
  whole entry has gone, not at each slice (round 2: ended at each slice,
  the hold freed one slice per 2 s, and 4 entries, 68,000 tracks, waited
  as long as typing lasted). So the waiting entries drain while keys
  keep coming: about one entry each 2 s.
- **A list that comes back with every value made**, the way and for the
  fields now in force, is not queued for "Prepared ahead" again (round
  3): nothing of it is looked at after the call.
- **A list changed on show** keeping nothing is defence in depth: the
  shell's live delta gives the model a list of its own (SH-KEEP), so no
  path of the window gives a changed list back with the same data.

Known: the first visit to a list is as before: a key pressed before
"Prepared ahead" has finished folds what is not made yet (about 98 ms
at 17,000 rows, at once after the switch).

Known (round 3; the orchestrator's ruling of 12-05 on the review of
round 2): keeping the values costs a little on some switches (+4.9 ms on
the first turn of a switch back, +0.6 to +2.4 ms in the artist browser,
measured at 17,000 rows) against 82 ms saved on the first key after a
switch back; a switch back, settled, equals `main`'s. And the entries
let go are freed in the turns after a write, up to about 23 ms each,
while no key is being typed.

Known (round 4; the orchestrator's rulings of 12-06 on the review of
round 3, at 17,000 rows, the default panel, on the branch without
AV-FILL): the first key after the window's own write is 68 ms against
60 on `d0a271b`, though the write and that key together are 80 against
166; no entry is freed on it. The `:` of `title:` is 9.5 ms over
`d0a271b`, 37.5 ms on the merge with AV-FILL.

Known (the lock package; the orchestrator's rulings of 12-06 on the
review of round 4, at 17,000 rows, on the merge with AV-FILL):
- **One call can overshoot the bound for a moment.** A write that lets
  every unheld kept list go (up to 16) sets them all aside in the one
  call; more than 4 then wait until they are freed, one a turn (the
  review's harness: 9 at most; with five sections, 4). Freeing them
  inside the call would put the cost round 3 took out of the write back
  into it.
- **The key after the window's own write** is 36.9 ms against 32.6 on
  `main` (+4.3), under 50. **The `:` of `title:`** is 36.0 against 27.0.
- **Memory** is 25 to 35 MB over `main` with five sections searched, and
  flat while typing.
`keysPrepared()` counts the tracks whose sort keys have been prepared
since the model was made (none in the given order).

The shell hands a section's kept tracks over as that very list
(library-shell.md, SH-KEEP), so a section chosen again is neither read
nor sorted. A narrowing (the artist browser) hands over a list of its
own each time, which is sorted as before (Known).

## 3. The page

### T-PAGE

`TrackListPage` (`trackListPage`) is, from top to bottom:

| Object name | What |
|---|---|
| `searchBox` | a `QLineEdit` with a placeholder text and a clear button |
| `trackView` | a `QTreeView` on the model: no tree decoration, whole rows selected, several rows at once, uniform row heights, nothing editable, columns the user can drag, a sort indicator in the header |
| `summaryLabel` | a `QLabel` showing the model's summary, kept up to date |

- **Search.** Typing in the box filters the list at once, with no Return
  needed. `setSearchText` does the same from code.
- **Sorting.** A click on a header calls the model's `sort`.
- **Selection.** `selectedTrackIds()` gives the selected tracks in the
  order shown. `selectTracks(ids)` selects exactly those of the ids that
  are shown. The selection belongs to the tracks, not the rows: after a
  sort, a filter or an update, the same tracks are selected, less those no
  longer shown. `selectionChanged()` is emitted when the set of selected
  tracks changed, and not when only the order did.
- **Activation.** A double-click, or Return on the current row, emits
  `trackActivated(id)`.
- **Context menu.** A right-click on a row opens `trackContextMenu`, which
  holds the registry's `Context` branch.
- **Commands.** The page implements `edit.selectAll` (all rows shown) and
  `edit.find` (the search box gets the focus with its text selected).

## Not in this version

- Album-and-tracks, artwork and other views; grouping headers.
- Choosing columns from a menu on the header; column widths remembered.
- Editing a cell in place (F2), drag and drop.
- Stars for ratings; a different look for missing files.
- Lists too large to hold in memory at once.

## Open parity questions

| Rule | Question for someone with MusicBee |
|---|---|
| T-COMPARE | Does "Track 2" sort before "Track 10"? Are accents ignored? Where do blank values go? |
| T-MODEL | What does a click on a header use as second and later sort keys? |
| T-SUMMARY | The exact wording of the status bar summary. |
