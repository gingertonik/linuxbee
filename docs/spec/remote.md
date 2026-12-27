# Remote library (Navidrome, OpenSubsonic)

The contract for `src/core/remote/`. Design: the planner's design 14 (Navidrome), ruled into 1.0 by the
owner on 2026-12-09. This file grows package by package; N-1 holds the catalogue and its sync.

## Sources

- Navidrome's Subsonic and OpenSubsonic API page (rewritten 2026-12-03), and
  `getOpenSubsonicExtensions` on a Navidrome 0.65.0 (`apiKeyAuthentication`, `formPost`,
  `transcodeOffset`, `transcoding`, `playbackReport`, `indexBasedQueue`, `songLyrics`,
  `topSongsByArtistId`).
- The OpenSubsonic documentation for each endpoint named below.

## RM-URI

A remote track's path is `navidrome://<server key>/song/<song id>`. The server key is linuxBee's own
short name for the server, given when it is added; the song id is the server's string id, kept as
it is (no format or length is assumed). `isRemote(path)` is true for exactly such a path;
`parseSongUri` gives the two parts back. Every local path in the library is absolute and clean, so it starts with
`/`, and no local path is ever taken as remote.

(N-5b round 2) **A song id is opaque.** It may hold any character a server sends (`/`, `..`, `%2f` among
them), and it is never joined to a path nor read as one: it goes to the server only as the value of `id`.
So a remote path never reaches a local file, however its id is spelt: **the library** takes it for no
file (a look-up by path finds nothing, and a play or skip of it changes no row), and the tag reader and
the cover finder never read it (RM-READ).

## RM-STORE

One server's catalogue is one SQLite file of its own, never the library's file: the songs, the
albums, the playlists with their songs in order. It also holds, in later packages, what is waiting
to be sent and the pins. Opening a file that does not exist creates it and its tables.

(round 2) The file is made readable and writable by its owner only (0600), and a folder the
catalogue makes for it, 0700; a folder that was there is left as it is. The file carries a schema
version (`PRAGMA user_version`; 1, and 2 from N-9a: RM-MBID).

(N-9b1 round 4) **Whose catalogue it is:** each pass that stores writes the server's address (as text, RM-PIN) into the
table `catalogue_for`, in the transaction that stores the songs. Lost settings can give a name to another server, and its file
is then still the old one's. **A file with no address** (every one written before this) is taken for this address's own.

## RM-TRACK

A song becomes a `LibraryTrack`:
- `path`: its RM-URI; `category`: `Remote`; `missing`: false;
- `sizeBytes`: the song's `size`; `playCount`: the server's `playCount`;
- `tags.format`: the song's `suffix`;
- `tags.audio`: duration (`duration` × 1000 ms), `bitRate`, `samplingRate`, `channelCount`;
- `tags.fields` (R-FIELDS: a field with no value has no entry):
  - Title, Artist, Album: `title`, `artist`, `album`;
  - Album Artist: `displayAlbumArtist`, else `albumArtist` names joined as the server joins them;
  - Track#, Disc#, Year: `track`, `discNumber`, `year`, when above 0;
  - Genre: `genre`;
  - Rating: `userRating` as whole stars (`"4"`), when 1 to 5;
  - Love: `"L"` when the song is `starred`.

## RM-SYNC

A sync is one full pass of the server:
1. songs: `search3` with an empty `query`, `artistCount=0`, `albumCount=0`, `songCount=1000`,
   and `songOffset` 0, 1000, 2000 ... until a page holds fewer than 1000;
2. albums: `getAlbumList2` with `type=alphabeticalByName`, `size=500`, by `offset`, the same way;
3. playlists: `getPlaylists`, then `getPlaylist` for each.

What it read is stored in one transaction at its end. Only a **completed** sync removes anything:
the songs, albums and playlists it did not see. A sync that stops part-way (a cut connection, an
error, a timeout) stores nothing and removes nothing, and its report says why.

(round 2) A pass also stops, storing nothing, when:
- an `ok` answer lacks the object its endpoint answers with (`searchResult3`, `albumList2`,
  `playlists`, `playlist`, `scanStatus`): that is not an empty library;
- a full page holds no song (or album) the pass has not read already: the server is not paging, and
  asking on would never end.

(round 3) And when, in an `ok` answer:
- the endpoint's object is there but is not a JSON object (`null`, a list, a string);
- a list it holds (`song`, `album`, `playlist`) is there but is not a list; absent is an empty page;
- an entry of such a list has no `id`: an entry with no id is unreadable, not no entry.

(round 3) A pass reads at most as many songs as `getScanStatus` counted, and one page; and at most as
many albums as the songs it read, and one page. Past that, the server is not paging as it said, and the
pass stops, storing nothing: a server whose every page holds new ids is not read for ever.

`start()` returns at once; the report comes from the event loop as `finished`.

## RM-SCAN

(round 2) A pass asks `getScanStatus` before its first page and after its last playlist. It stops,
storing nothing, when the server is scanning at either time, or when `lastScan` or `count` differ
between the two: the pages were read from a library that changed under them, and a completed pass
would remove songs still on the server and keep songs gone from it.

## RM-AUTH

Every request carries `apiKey` and none of `u`, `p`, `t` or `s` (Navidrome answers error 43 to a
mix); `c=linuxBee`, with no version in it, so that the server keeps one player for it; `v=1.16.1`;
`f=json`; and the header `User-Agent: linuxBee/<version>`.

(round 2) Every request is a `POST` whose parameters are a form body (`application/x-www-form-
urlencoded`; the server's `formPost` extension), so that the key is in no address: not in a log of
the server or a proxy, not in a library's error text. No redirect is followed.

When the server answers an error from 40 to 44 (round 2: 41 and 42 too, which are ways of signing
in that are not taken), the sync stops at once with "Navidrome refused the
key.", and from then on that Sync asks the server nothing: each `start()` answers the same at once.
Five failed logins in 20 s lock the user out of his own server for 20 s, the right key included, so
a refused key is never tried again by itself; a new key makes a new Sync.

## RM-TIMEOUT

A request with no answer within 10 s (or the time `setTimeoutMs` set) ends the sync with
"Navidrome did not answer.", and stores nothing.

(round 2) The time bounds the whole answer, not only the silence between two bytes: a server that
sends one byte a second is cut at the time all the same. An answer that ends before its stated
length ends the sync with "Navidrome's answer was cut short.".

## RM-SIZE

(round 2; N-1L) An answer longer than **16 MiB** is not read on: the sync ends, storing nothing, with
"Navidrome gave an answer linuxBee could not read.".
- **Why 16 MiB:** parsing costs about 15 times an answer's size (the N-1 review measured a 63 MiB
  answer past 1 GB), so 16 MiB peaks near 276 MB.
- **What it still allows:** a page of 1,000 songs is about 1 MB, and a playlist entry about 0.7 KB, so
  16 MiB holds a playlist of about 20,000 songs.

## RM-ONLY

When the environment holds `LINUXBEE_REMOTE_ONLY` (a list of hosts, by commas), the client reaches
those hosts and no other: an address with another host ends the sync before any connection, with
words naming the host. (round 2) Set and empty, it means this machine only (`127.0.0.1`, `::1`,
`localhost`), never "anything". The tests set it to `127.0.0.1` for every test, so that no test can reach a
real server, whatever is in the keyring of the one who runs them.

## RM-HTTP

Plain `http` is allowed only to loopback (`127.0.0.0/8`, `::1`, `localhost`) and to the tailnet's
addresses (`100.64.0.0/10`, `fd7a:115c:a1e0::/48`), whose traffic WireGuard encrypts. (round 2) A
name is not enough, `*.ts.net` included: a name can resolve to any address, so a server reached by
name needs `https` (Tailscale gives `*.ts.net` names certificates). Any other address must be `https`; an `http` one ends the sync before any connection with
words saying https is needed. No other scheme is accepted.

## RM-SECRET

The API key is never written anywhere by this subsystem: not to the catalogue's file or anything
beside it, not to any message, warning or error text, not to a report. A request is never logged
with its query.

## RM-SYNC, round 4: every answer, field by field

Nothing is removed or replaced except when a completed pass is stored. So every answer is read so that a
pass cannot complete having misread it. In an `ok` answer of any endpoint:
- each entry of a list is a JSON object;
- an id (`id`, a playlist entry's `id`) is a non-empty string or a whole number;
- every other field read is absent or of its own type:
  - text (N-9a: `musicBrainzId` too): a string;
  - `track`, `discNumber`, `year`, `duration`, `bitRate`, `samplingRate`, `channelCount`, `userRating`,
    `playCount`, `size`, an album's `year` and `songCount`: a number;
  - `starred`: a string or a bool;
  - `albumArtists`: a list of objects whose `name` is a string;
  - a playlist's `readonly`: a bool.

Anything else stops the pass, storing nothing.

- **`getScanStatus`:**
  - `scanning` is a bool;
  - `count` is a whole number of at least 0;
  - `lastScan` is a string, or absent.

  Each is required where said; otherwise the pass stops.
- **`getPlaylists`:** a listed playlist with no id stops the pass. Skipping it would remove it.
- **`getPlaylist`:** the playlist's `id` is the id asked for. Its `entry` is absent (no songs) or a
  list.

**How the pages end:**
- **Songs:**
  - an empty page ends them;
  - a short page ends them only when the songs read reach `count`; otherwise the next page is asked for
    at the offset reached;
  - (N-1L) once a short page has not ended them, the server pages by less than asked: from then on
    only an empty page ends them. A stale-low `count` then cannot end the songs early.
- **Albums:** only an empty page ends them; a short page is asked on from the offset reached.
- **Any page:** a page that is not empty and holds no id the pass has not read already stops it.
- **The bounds:** songs read ≤ `count` + 1,000 and albums read ≤ songs read + 500, checked after every
  page, short ones included. Songs past their bound stop the pass with: "Navidrome sent more songs
  than its scan status counts; nothing was stored. Run a full scan in Navidrome, then sync again."

**Removals held:** a pass that completes having read fewer distinct songs than `count` stores what it
read and removes nothing: no song, no album, no playlist, and no playlist it did not read is changed.
Its report says `removalsHeld`.

(N-9b1 round 4) **Over another address's file nothing is held back:** its songs, albums and lists go, what was read is stored,
and the address is written. Else a server whose every pass is held would never have a catalogue of its own. The queue in that file
is not touched.

(N-1L) **A held pass empties no playlist either:** a read playlist that comes back with no entry keeps
the entries it had, and is not counted in `playlistsRemoved`. A read playlist that has entries is
stored as read, held or not. **Why that line:** a user who sees only part of Navidrome's libraries has
every pass held, and freezing every playlist would leave his playlists stale for ever. Emptying is the
change that loses what he had.

## RM-BUDGET

One pass reads at most:
- 128 MiB of answers;
- 200,000 entries (songs, albums, playlists listed, and playlist entries);
- 2,000 requests.

**None of these comes from the server.** Past any of them, the pass stops with: "Navidrome's answers
passed what one sync reads (128 MiB, 200,000 entries or 2,000 requests); nothing was stored."

## The report (round 4)

- `removed`: songs removed.
- `playlistsRemoved`: playlists removed, and playlists emptied (they held entries and now hold none).
- `removalsHeld`: as above.

## Known (N-1L)

- **Albums have no count to hold against:** an album list that ends early (an empty first page) on a
  completed pass removes the albums not read. Albums are rebuilt by the next pass, and nothing of the
  owner's is kept in them.
- **A capped server whose whole library fits in its first page,** with a stale count, still ends there.
- **`albumArtists: [{}, {"name":"B"}]`** is stored as ` • B`.
- **Two answers near the cap can stand together** within the 128 MiB budget: the peak is bounded, but
  above one answer's.

## Known (round 3)

- RM-SCAN sees only what `getScanStatus` says: a library that changes without its scan status changing
  is read as it is, and a completed pass then removes what it did not see.
- A catalogue file from a later version, stamped back to version 1 by hand, is opened as version 1.
- The catalogue's file and folders are made at the umask and narrowed afterwards (RM-SECRET), not made
  at their final modes.
- A sync whose catalogue is destroyed reads the rest of the pass before it says so.
- (round 4) A user who sees less than Navidrome's `count` (which spans every library) never has
  removals applied; stale songs stay in the catalogue.
- (round 4) A server that sends well-formed, wrong data is believed.
- (round 4) A library over RM-BUDGET cannot be synced.

## RM-KEYS

API keys are kept in a key store, never in a file of linuxBee's own. The window's key store is the
system keyring, through QtKeychain (KWallet on KDE, the Secret Service elsewhere); tests use one in
memory. A key store that cannot be used (no keyring running, none installed, the user refused it)
says why, and then nothing is kept at all (RM-SAVE).

## RM-SAVE

The server list lives in the settings, under `remote/servers`: for each server its key (`n1`,
`n2` ... in the order added, never reused, since later packages keep pins and plays by it), its
address, and the key store's name for its API key. **The API key itself is never in the
settings.**

Adding a server checks, in this order, and keeps nothing at all on a refusal, with words:
1. the address is a valid `http` or `https` address, and RM-HTTP allows it;
   - (round 2) it holds no user name, password, query or fragment, any of which would be kept in the
     settings and shown in the list as typed;
   - (N2L) its path holds only letters, digits and `-`, `.`, `_` and `~` between its slashes (as
     decoded), and never the API key, in any case: so no `;apiKey=`, no `%3F`, no key as a segment. A
     proxy's prefix (`/navidrome`, `/music/navidrome`) is still an address. The words never repeat
     what was typed;
   - (N2L) an `@` in the address's authority is refused, with or without anything before it;
   - (round 2) no server in the list has the same address (scheme, host, port and path, a trailing
     slash aside): one entry per address. (N-9b1 round 3) What makes two addresses the same is decided in one place, for
     this, for the queue's carry (RM-PLAYS) and for the kept songs (RM-PIN);
2. an API key was given;
3. the key store takes the key. (Round 2) Asking whether a store can be used is not enough: the
   system keyring's library answers yes even with no keyring running. Only a write that succeeds
   counts.

Only then is the entry written to the settings. Removing a server removes its key from the key
store and its entry from the settings.

## RM-CHECK

A check asks the server `ping` once, with the key, under RM-AUTH, RM-ONLY and RM-TIMEOUT. Its
words are `Navidrome <serverVersion> answered.`, `Navidrome refused the key.`, or `Navidrome did not
answer.`; it says whether the key was refused, and is never repeated by itself.

(Round 2) **`Navidrome did not answer.` means only that no connection was made or no answer came in
time** (`unreachable()`). An answer that is not Subsonic's says `Navidrome answered with HTTP <code>.`
(a 401, a 403, Navidrome's 429 while it locks out a key tried too often, a 5xx). Any other answer it
cannot read says `Navidrome gave an answer linuxBee could not read.`; an RM-ONLY or RM-HTTP refusal
gives its own words. None of these is unreachable.

## RM-PAGE

Preferences has a page **Navidrome**:
- an address field;
- a key field, shown as dots;
- **Add**;
- the list of servers kept, by address;
- **Remove**, for the one chosen;
- a line of words.

**Add** (round 2) **keeps the server first** (RM-SAVE), and only then checks it (RM-CHECK). So
every refusal, the key store's own write included, comes before the server hears the key: **a key is
never sent to a server when it cannot be kept.**
- **RM-SAVE refused:** no request is made, nothing is kept, and the line gives RM-SAVE's words and
  `Nothing was kept`. The key stays in its field, so nothing typed is lost.
- **It answered:** the server stays kept, the line shows the check's words, and the key field is
  emptied.
- **It did not answer** (RM-CHECK's `unreachable()`): the server stays kept (the owner may add it away
  from home), the key field is emptied, and the line says `Kept. Navidrome did not answer; linuxBee
  will try again.`
- **Anything else** (the key refused; an HTTP answer that is not Subsonic's; an answer it cannot read):
  the server is taken back out, key and entry, and the line says the check's words (`Navidrome
  refused the key.` for a refused key) and `Nothing was kept.` The key stays in its field.

**Remove** that the key store refuses (a locked keyring) leaves the server in the list, and the line
says the store's words and `Nothing was removed.`

(N2L) **The key store's words** are shown as it gives them (they name what to look for), ended by a
full stop when they have none, before the page's own: `The key could not be kept: <the store's
words>. Nothing was kept.` A refused take-back says `<the check's words> The server could not be
taken back out: The key could not be removed: <the store's words>.`, and never `Nothing was kept`.

Adding and removing take effect at once: nothing on the page waits for the dialog's Apply.

## Known (N2L)

- `localhost`, `127.0.0.1` and `[::1]` (and `[::ffff:127.0.0.1]`, a trailing-dot host) are separate
  entries: one entry per address, as written, not per machine.

## Known (N-2 round 2)

- No locked test reaches the real keyring: that `KeychainStore::remove` removes the entry, and
  KWallet itself, are for the review to try.
- A read from a locked keyring is reported as "no such key" (QtKeychain's mapping); N-4 says what the
  window shows for it.
- A damaged `remote/nextServer` with an empty list can give `n1` again; nothing else records the
  numbers used.
- A refused Add uses up its server number (RM-SAVE: never reused).

## RM-GUARD

A remote track's tags and file belong to the server (and, on the owner's server, to his own
tagging and organising). No part of linuxBee changes anything for one. Each place that could is
guarded **before it looks at the path at all**: a remote path made "clean" by the path code
becomes a relative path (`navidrome:/k1/song/...`) that can name a real file under the current
folder. In every case the words are the same:

    Tracks on Navidrome cannot be changed here: their files are on the server.

- **Saving tags** (`writeTags`, by every caller: the editor, the tag tools, auto-tag, rating and
  Love, cover pictures): `NotWritable`, those words as its only problem, nothing read or written.
- **Undo** (`TagUndo::write`): the same answer; its writer is never asked and the step records no
  file.
- **Organise** (`planOrganise`): the entry has `remote` set, status `NotFound`, its `source` as
  given and no target; nothing is made.
- **The trash** (`moveFilesToTrashWith`, `sendToTrashWith`): `Refused` with those words as its
  reason, and `NotTaken`; the mover is never asked.
- **Convert** (`convertFile`): `InvalidJob` with those words; ffmpeg is never started and nothing
  is made.
- **A local playlist file** (`PlaylistStore`): `append` leaves remote paths out (and counts only
  what it added); `setTracks` with any remote path is refused whole. A local playlist file is
  read by other programs, which cannot play such a path. (Copying a list to the server is N-8.)
- **The command line:** `linuxbeectl`, given a remote path anywhere among any command's
  arguments, prints `<the path> is a track on Navidrome; linuxbeectl works on files on this
  computer.` on standard error and exits 3, before the command looks at anything (no profile is
  made, no file opened).

Rating and Love for remote tracks are sent to the server instead, in N-7; until then they are
refused here like any tag.

**Round 2: the scheme, not only the track.** `isRemote` is true only for a well-formed track
(`navidrome://<key>/song/<id>`). Every guard above asks `claimsRemote` instead: true for any text whose
scheme is `navidrome`, in any case (URI schemes have none), percent-encoded or not (decoded until it no
longer changes), well-formed or not (`navidrome://k1/song`, `navidrome://k1/song/`, `navidrome:/...`,
`navidrome:k1/...`, `navidrome:///...`, `//` and `..` inside). What is not a well-formed track is refused
as remote, never treated as a local path. A local path is never refused: it is absolute (L-PATH), or
starts with `./`; a local folder literally named `navidrome:` is reached that way.

The guards also cover where a file is **written**, not only what is read:
- **Convert:** a destination that claims remote: `InvalidJob` with the words; ffmpeg is never started.
- **Organise:** a target folder that claims remote: every entry is planned as a remote one (`remote`,
  `NotFound`, no target), so nothing moves.
- **The library:** `Library::open` of a database path that claims remote returns nothing, with the
  words as its error; no file or folder is made. (N-3L) `Library::openToRead` the same, before SQLite is
  asked, so no `-shm` or `-wal` is made beside a real database at the folded place.
- (N-3L) **Organise's inputs** are told apart by a key that keeps a claiming text as given. So a local
  file whose clean path equals a claiming text's folded form is an input of its own, and is organised.

(N-3L) **A leading byte-order mark** (U+FEFF, one or more) is not part of the text: what follows it
decides. A claiming text after it still claims remote, and an absolute local path after it is still
local. A mark anywhere else is part of the text.

**The command line:** an argument that claims remote is refused, and so is an option's value given in
the same argument (`--to=VALUE`: the text after the first `=` of an argument that starts with `-`). A
well-formed track keeps round 1's words; anything else that claims remote says
`<the text> names Navidrome, not a file; linuxbeectl works on files on this computer.` Both exit 3
before the command looks at anything. A value that only carries such a text further in
(`--set=Title=navidrome://...`) is a value, not a path, and is taken.

Known (round 2):
- `executeOrganise` still looks (read only) at a remote entry's text before skipping it; it can only
  add a refusal.
- `playlist convert` copies a line that claims remote as text into the local playlist file it writes;
  nothing reads such a line as a local file, since every guard refuses it.
- A refused remote input to the trash is reported with its text as given, not made absolute and clean.
- A text argument that is not a path but starts with the scheme (a `tagtool` pattern) is refused too.
- (N-3L) A positional argument after `--` that starts with `-` and holds `=navidrome:` (`-- -x=navidrome:a`)
  is read by the option rule and refused, though it names a relative local file. L-PATH's local paths are
  absolute, so `./-x=navidrome:a` reaches such a file.
- (N-3L) `Library::openToRead` leaves `-shm` and `-wal` beside any local database in WAL mode, against
  L-READ's "makes nothing". It is not a remote matter, and goes in a package of its own.

## RM-NODES

Each server kept (RM-SAVE) is a node in the navigator, `remote:<server key>`, titled `Navidrome
(<host>)`. The nodes sit below the library sections, the playlists and Playing Tracks. Under each
are the server's playlists, `remote:<server key>/playlist:<id>`, by name.

- **The server's node** shows every song in its catalogue.
- **A playlist's node** shows its songs in the playlist's order (T-GIVEN).

**At start,** the nodes show what each catalogue (RM-STORE) holds, at once and without the
network. Then every server is synced in the background (RM-SYNC).

**View > Refresh** on a remote node syncs that node's server again. On any other node it syncs
nothing. Each sync's end puts a line in the status bar, and the shown node is read again:
- `Navidrome (<host>): <n> songs.` when the sync completed;
- `Navidrome (<host>): Navidrome refused the key.` After that the server is asked nothing more
  until it is removed and added again in Preferences (RM-STATE, RM-AUTH);
- `Navidrome (<host>): <n> songs. Fewer songs were read than Navidrome counts, so nothing was
  removed.` when the sync completed with its removals held (RM-SYNC round 4, `removalsHeld`);
- `Navidrome (<host>): Navidrome did not answer. Showing what was synced before.`;
- otherwise `Navidrome (<host>): ` and the sync's own words.

`synced()` comes once for every server at each `syncAll()`, whether or not it was asked anything.

A server with no catalogue yet and no answer has a node with no tracks.

## RM-WINDOW

**Ids:** in the window, a remote track has an id below 0, unique across every server and the same
for one song wherever it is shown. No library track has such an id.

**Playing Tracks** shows a remote track from its catalogue. A remote path no catalogue holds is
left out.

**Commands:** while any selected track is remote, every command that changes a file, its tags, the
library, or a local playlist is off:
- Edit Tags;
- Delete Files and Organise;
- Convert;
- the tagging tools: every `tools.tagging.*` command, Auto-Tag by Album and Reset Play/Skip Counts
  included (a remote track is not the library's to count);
- Add to Playlist;
- Send to.

**In a remote node, Remove from Library is off as well.** In Playing Tracks, Remove keeps its own
meaning, taking the track off the queue.

(N-5c) **Play Now, Queue Next and Queue Last are on** for a remote selection, as for a local one: they
change no file, and a remote track plays (RM-PLAY). They are on whatever the backend: with one that does
not play remote, the player never hands it a remote path and says `Navidrome songs cannot be played
yet.` (RM-READ). Commands that change nothing stay on. RM-GUARD stays the backstop beneath all of this.

**Speed (D40), counted by `catalogueReads()`:** choosing a remote node reads its catalogue's songs
once; a selection change reads none; Playing Tracks reads each server's catalogue at most once for
the whole node, never once per row. The playlists under a server's node come from the catalogue
(`Catalogue::playlists()`, RM-STORE), by name.

The window's commands are on once a shell implements them (H-IMPLEMENT), and no other shell turns
them off; the remote shell does, for the commands above, while the selection holds a remote track,
and turns each back on, when it is implemented, once it does not.

## RM-STATE

(N-4; choice 8 of N-2's review.) Each server kept has a state in the settings: **not checked** (as
added, and every server kept before there was a state), **checked** (a check answered or a sync
completed), or **refused** (its key refused, by a check or a sync).
- **Preferences:** the page's check that answers marks the server checked; one with no answer leaves it
  not checked. The list shows `<address> (not checked)` and `<address> (key refused)`; a checked
  server, its address alone.
- **Before a server not checked is synced,** it is checked once (RM-CHECK). It answered: checked, and
  the sync follows. Its key refused: refused, `Navidrome (<host>): Navidrome refused the key.`, and no
  sync. Anything else: it stays not checked, the line says the check's words as for a sync, and no
  sync.
- **A refused server is asked nothing,** neither a check nor a sync, until it is removed and added
  again in Preferences. So no click of linuxBee's adds to Navidrome's lockout after refused keys.

## RM-WINDOW, the off-list (N4-LOCKS)

The off-list is **open**: with a remote track in the selection, every command of the window is off but
the read-only ones below, which are left as their own shells leave them. A command added to the
catalogue later, or implemented later, is off until it is ruled onto this list.

**On:**
- the player's controls (`controls.*`), which act on the queue, not on the selection;
- `edit.find`, `edit.preferences` and `edit.selectAll`;
- `file.addFiles`, `file.scanFolders`, `file.scanStop`, `file.library.import`, `file.library.relink`,
  `file.library.statistics`, `file.playlists.import`, `file.playlists.new`, `file.playlists.newAuto` and
  `file.quit`, which act on no selected track;
- `help.*`, `tools.rescanAll` and `view.*`;
- (N-5c) `track.playNow`, `track.queueNext` and `track.queueLast`.

**Off, with the reason where it is not plain:**
- `edit.copyTags`, which would read the selection's files;
- `edit.undo`, which writes, though not to the selection; off while a remote track is selected, as the
  cheaper rule;
- `playing.rate.*`, which acts on the playing track. (N-5c) No shell implements it yet. Whichever does
  rates a library file only: **with a remote track playing it is off**, whatever is selected, since a
  rating there would be the server's to keep (N-6). With a remote track selected it stays off, as the
  cheaper rule;
- `file.locate` and `file.playlists.export`;
- everything else that acts on the selection.

`file.remove` keeps its own rule: off in a remote node, and Remove from Queue in Playing Tracks.

## RM-READ

(N4-LOCKS; for good.) **A remote path is never read as a local file.** A file API folds the URI's
`//` to `/` and reads `./navidrome:/<key>/song/<id>` in the working folder. So every entry point that
reads a file by its path asks `remote::claimsRemote(path)` first, and reads nothing for it:
- **`readTags`** answers `NotFound`.
- **`findCover`** answers no cover.
- **The player** gives its backend no remote path, neither to load nor as the next file:
  - a remote entry fails as X-ERROR does, reported from the event loop (X-BACKEND), with the words
    `Navidrome songs cannot be played yet.`;
  - a local track followed by a remote one names no next file.

**N-5b changes the player's part only:** the player hands a remote path to a backend that plays
remote (`AudioBackend::playsRemote()`, RM-PLAY), to load and as the next file, and to no other. With
any other backend the rules above stand as written. Nothing ever falls back to a local path.

## PS-REMOTE

(N4-LOCKS; N-5b.) **With a backend that does not play remote** (RM-PLAY), **nothing is played from a
remote row.** With one that does, a play request plays the list as given, remote rows and local, from
the chosen row. Every gesture that plays from a list
reaches the playback shell as a play request: the track list's Return and double-click, and the album
view's.
- **A request whose chosen row is remote** changes neither the queue nor the player, and the status bar
  says `Navidrome songs cannot be played yet.`
- **From a local row,** the queue takes the list's local rows only, in their order, and plays the
  chosen one.

The play commands (Play Now, Queue Next, Queue Last) stay off for a remote selection in N-5b
(RM-WINDOW); turning them on is a follow-up of its own. RM-READ holds beneath.

## D40, the playlist node (N4-LOCKS)

A remote playlist node looks up each of its songs in the catalogue once (`Catalogue::track`, one
indexed read per row), and never reads the whole catalogue for a playlist. `catalogueReads()` counts
whole-catalogue reads only, so a playlist node adds none.

The N-4 review measured this as right: a 5,000-song playlist takes 133 ms in Debug. A whole read per
playlist would be about 200 times slower for a 100-song one.

## Known (N-4 review)

For the UX package:
- a server added or removed in Preferences changes no node until restart;
- a View > Refresh on a removed server ends with no words;
- a window closed on a remote node reopens on Music;
- `1 songs.`;
- "Showing what was synced before." for a server never synced;
- two servers on one host get the same title.

Not for this package:
- KWallet itself is untested (gnome-keyring on a private bus was);
- in a test rig that rebuilds the library shell over the same window, Select All crashes on the old page.
  The app never does this.

## RM-RELAY

(N-5a.) **What ffmpeg is given for a remote track is an address of the relay, never the server's.**
The key would otherwise be in ffmpeg's arguments, which any process can read in `/proc`.
- **Where it listens:** `127.0.0.1` only, on a port the system picks; a connection to any other address
  (127.0.0.2 included) is refused. It is the program's one listener.
- **It serves from a thread of its own,** so bytes flow while the window's thread is busy, and a caller
  may block waiting on it. Its calls (`open`, `release`, `state` ...) may be made from the owner's
  thread.
- **Its addresses:** `open(server, songId)` hands out `http://127.0.0.1:<port>/<token>`. The token is 32
  lowercase hex digits from a cryptographic source, new for every address, and asks the server nothing.
  - **No address** for an empty song id, or for a server the client may not reach (RM-ONLY, RM-HTTP).
  - **An address is served until it is released.** It may be asked for many times (a seek is a new
    request), each request on its own.
- **Anything else is answered 404** with no body, and the server is asked nothing: another path, a
  token changed by one digit or in case, a released one.
- **What it asks the server:** `stream` by POST, with `id`, `format=raw` and the key in the form body,
  as RM-AUTH. **The key is in no address,** the relay's or the server's request line. (N-5a round 2)
  **The only `Range` the relay reads** is one `bytes=A-` or `bytes=A-B`, with A no more than B; any other
  (a suffix, several ranges, another unit, a mistake) is read as no `Range` (the whole song, 200), and
  the server is only ever sent a `Range` the relay wrote. A `Range` asked of the relay is asked of the
  server, and its status, `Content-Range` and `Content-Length` are passed
  back.
- **A range past the song's end:** the server's 416 is passed back with its `Content-Range`, and that
  read ends; the address stays open.
- **An answer that is not the song's bytes** (Subsonic's JSON, or an HTTP status that is not 200, 206
  or 416): the client gets an error status (502) and no bytes. The address fails, with
  `Navidrome refused the key.` for RM-AUTH's codes 40 to 44, and otherwise
  `The server could not be reached.` RM-AUTH holds: once a server refuses the key, the relay asks it
  nothing more. `open` gives no address for it, and a prefetch for it asks nothing.
- **Bytes are passed as the client takes them:** at most 8 MiB of one answer is held for a client that
  has not taken it, and the relay then stops reading from the server.

## RM-RESUME

(N-5a.) **A break in the server's answer** (it ends before its `Content-Length`, or the connection is
reset) is not passed on at once.
- **A failure before any answer** (the connection refused, or cut before the headers) is a break too.
- **The relay asks again,** with `Range: bytes=<the next byte>-` (or to the range's end), and goes on
  asking for up to 15 s from the break, measured with a precise timer: never less. What comes is passed on after the bytes already sent, so the
  client sees one whole answer, exactly.
- (N-5a round 2) **The same song only:** the relay keeps the first answer's total size and its
  validator (a strong `ETag`, else `Last-Modified`), or the held head's, and asks again with
  `If-Range: <validator>`. A resumed answer is passed on only when it is a 206 from the next byte, of
  the same total, with the same validator. Anything else (the song was replaced during the break) is
  never spliced on: the client's answer ends before its length and the address fails, as past 15 s.
- (N-5a round 2) **A break before the first byte** of the body is a break like any other: the relay
  asks again with `Range: bytes=0-`.
- (N5A-LOCKS) **A weak `ETag`** (`W/"..."`) is kept beside the validator and compared too: a resumed
  answer whose `ETag`, weak or strong, differs from the first one's is never spliced on. A weak tag is
  never sent in `If-Range` (RFC 9110 lets a server match only a strong one there, so an unchanged song
  would come back whole and fail).
- (N5A-LOCKS) **An answer of unknown length** (chunked, with no `Content-Length`: a transcode's can be)
  is not resumed after a break: with no total, nothing shows that a resume is the same song. The
  address fails; the client's answer, which has no length either, may look whole, and the engine asks
  the address's state at every end (RM-PLAY).
- (N-5a round 2) **The resume time runs from the first break** until bytes flow again; headers alone
  do not stop it. The relay asks again from the next byte it has passed on to the client, never from
  what it had read and not yet passed on.
- **Past 15 s,** the relay ends the client's answer before its `Content-Length` and the address
  fails, with `The server could not be reached.` The engine (N-5b) then reports a failure, never an
  end.

## RM-PREFETCH

(N-5a.) `prefetch(server, songId)` asks for the song's first 1 MiB (`Range: bytes=0-1048575`) at once,
and holds it.
- **A later request** of an address for that song, whose range starts within what is held, is answered
  from it at once. Ending within it, the server is not asked; past it (ffmpeg opens with `bytes=0-`),
  the rest is asked of the server from the byte after the head, as after a break, and passed on after
  it. A range that starts past the head is asked of the server as usual.
- **At most two songs are held;** a third pushes out the oldest. A prefetch that fails holds nothing
  and fails no address.

## Known (N-5a round 2)

- **Qt's connections to one host** (16, raised from Qt's 6 in round 2): with all of them stopped
  mid-answer, the next request waits for a connection, and is failed as a silent server after 45 s;
  that address is dead for good. N-5b opens a fresh address for each play (RM-PLAY). Playback uses one
  address at a time (two at a join).
- **Idle connections:** the relay keeps 256 client slots, and resets the rest; any local process can
  hold a request off for up to 10 s. A single-user desktop's local processes are the user's own.
- **What Navidrome 0.65 sends** for `stream` with `format=raw` (read in its source by the round 2
  review, `logs/review-fix-n5ar2-review.md`): Go's `http.ServeContent`, so always a `Content-Length`,
  `Last-Modified` from the file's modification time, and **no `ETag`**. Go ignores `If-Range` on a POST,
  so the relay's own `Last-Modified` and size comparison is what catches a change.
- **A file replaced on disk but not yet rescanned** keeps the old `Last-Modified`; only a change of size
  tells it apart. A same-size replacement then cannot be told apart by any relay.
- **One honest case fails:** the same bytes with a new modification time (rescanned during the 15 s
  break) fail the address, as the validator rule requires.
- **A server that ignores `Range`:** for `bytes=0-999` the relay answers 206 with the asked bytes, not
  the server's 200.

## RM-PLAY

(N-5b.) **How a remote track plays.** The audio engine is given a `RemoteSource` (the window's is a
`RelaySource` over the relay and the catalogues); with one, `playsRemote()` is true.
- **Tags:** a remote path's length and format come from the source (its catalogue), never from the
  network or a file. A song no catalogue holds fails, with `The song is not in Navidrome's catalogue.`
- **What ffmpeg opens:** a fresh relay address, asked of the source at every start of ffmpeg for that
  file (a play, a seek, a join's next file). **The API key is in no argument of ffmpeg's**, nor in
  anything else a process can read in `/proc`. An address that cannot be had fails with the source's
  words (`The server could not be reached.`, or `Navidrome refused the key.`).
- **Every end of ffmpeg's output** asks the source whether that address failed (RM-RESUME, RM-RELAY).
  If it did, the file **fails** with the source's words: `failed()`, never `ended()`, and so it is never
  counted as played (X-ERROR), even when ffmpeg ended as if the file were whole.
- **A seek** is AE-SEEK unchanged: a new ffmpeg at `-ss`, on a fresh address, which asks the relay for
  the bytes it needs by `Range`.
- **The next file** (AE-NEXT): its head is prefetched (RM-PREFETCH) when it is named, so a join of two
  remote files is as exact as one of two local files.
- **Addresses are released** when ffmpeg is done with them.
- **With no source,** a remote path fails with RM-READ's words, `Navidrome songs cannot be played yet.`,
  and ffmpeg is never started for it.

**The window's source** (after the N-5b proof):
- **Servers and keys are read on the window's thread,** where the settings and the key store live, and
  given to the source as one snapshot (`RelaySource::setServers`): at start, and whenever the list
  changes. The engine's threads read the snapshot under a lock, and never wait on the window's thread.
  A server not in it cannot be reached (`The server could not be reached.`).
- **A song is read from its catalogue** with `readCatalogueTrack`: a connection of its own, read-only,
  from any thread, and **it waits out a writer** (a sync storing) for up to 2 s, so a song loaded during
  a sync is found.
- **A refused key** (RM-AUTH) is the relay's to hold (`Relay::refused`): every play of that server's
  songs fails with `Navidrome refused the key.`, and the server is asked nothing more.
- **The window's backend** is a `ThreadedAudioBackend` over `makeDeviceBackendWith(source)`; it answers
  `playsRemote()` as its engine does (AT-REMOTE), so the player and the shell hand it remote paths.
- **Lifetime:** the source outlives the backend and every tag read the backend started, the next file's
  on its detached thread included. The window keeps it until the program ends.

**Round 2 (N-5b round 2):**
- **Counts:** a remote song's play or skip changes nothing local: the player counts it (X-LISTEN) and
  the library takes it for no file (RM-URI). Counting on the server (Navidrome's play count, a
  scrobble) is N-6. A remote song that fails is never counted, however much was heard (X-ERROR).
- **The list's changes:** `serverListChanges()` is told after every add and remove a `ServerList`
  makes, and the window rebuilds its snapshot from it at once: a server removed in Preferences is asked
  nothing more, and given its key no more, from that moment (not only after a sync).
- **Releasing:** every address the engine opens is released when its ffmpeg is done with it (an end, a
  seek, a next file, a stop); the relay then answers it 404.
- **The 2 s wait** is linuxBee's own: `readCatalogueTrack` gives up after about 2 s of a writer's lock,
  whatever the database driver's own wait (Qt's is 5 s), so the engine's thread is never held longer.
- **Words:**
  - a song the server no longer has (Subsonic's error 70 to `stream`): `The song is no longer on the
    server.` The server answered, so it is not "could not be reached", and the key is not refused;
  - a failure, and the bar's title, name a remote song as its catalogue holds it, `Artist - Title`
    (PS-TITLE, PS-ERROR; the shell is given the source, `PlaybackShell::setRemoteSource`). A song the
    catalogue does not name is `a Navidrome song`: never its id.

## RM-PLAYS

(N-6; design 14, section 5.1.) What linuxBee tells Navidrome of what was heard, by `scrobble`, a form POST with
the key in its body (RM-SECRET), only to the servers of the snapshot (RM-PLAY), and nothing for a local file
(linuxBee has no Last.fm of its own; the server forwards, per its own switch).
- **Now playing:** when a remote song becomes the current entry, `scrobble` with `submission=false`. It is never
  queued and never sent again: a stale now-playing is worth nothing.
- **A play:** when X-COUNT counts a remote song as played, the play is written to its server's queue (the
  `pending` table of `<data>/remote/<key>/remote.db`, beside the catalogue) **before anything else is done with
  it**, then sent as `scrobble` with `submission=true` and `time`, in ms since 1970: **when the play began**.
  That is when its entry became current, or, under Repeat One, when the pass before it was counted. A skip,
  or a play counted as neither, is sent nothing.
- **Once per play:** X-COUNT decides once; a gapless join counts the song that ended once; Repeat One once
  per pass.
- **In order:** a server's queue is sent oldest first, one send at a time. A play counted while the server is
  not reached (or not in the snapshot) is kept and sent later, unchanged, in its place.
- **No answer** (the request went out and nothing came back, or the server was not reached): the same play is
  sent again after a wait (30 s), **unchanged**, the same id and `time`, before any later play. The owner chose
  this on 12-09: no play is lost, and a play may then count twice on the server.
- **A refused key** (RM-AUTH): that server is asked nothing more until the program starts again; its queue is
  kept.
- **A vanished id:** Navidrome takes a `scrobble` for an id it does not hold and drops it, so before a play is
  sent its id is looked for in the catalogue. Not there, the song is looked for again, by (album id, disc,
  track), then by (album, album artist, disc, track, title), as they were when the play was counted. Found: the
  play is sent with the id found. Not found: the play is **kept, never sent**, and said: `1 play could not be
  sent: its song is no longer on the server` (`2 plays could not be sent: their songs are no longer on the
  server`). A catalogue that holds no song yet looks nothing up. (N-9a) The song's recording id is tried before both: RM-MBID.
- (N-6 round 2) **A play the queue cannot take** (a full disk, a second writer holding `remote.db` past its wait, a
  folder that cannot be written) is held in memory, in its place, written at the next try (before every send), and
  meanwhile sent from memory after the plays of the file. It is said: `notWritten(key, count)`, `1 play could not be
  saved: it is sent as soon as it can be, and lost if linuxBee closes first`; and 0 once all are written. Only
  then can a play be lost, and never silently.
- (N-6 round 2) **A queue is sent nothing until a sync of this run has completed** for its server
  (`catalogueSynced`): a song may have a new id since linuxBee was closed (N-7c: moved and re-tagged between two of
  Navidrome's scans; one re-tagged in its place, or only moved, keeps its id), and the server takes a stale one and
  drops the play. Now-playing goes at once. A server whose syncs never complete keeps its queue.
- (N-6 round 2) **A re-added server:** Remove and Add (the only way to change a key) gives a new server name. Plays
  waiting under a server name no longer in the snapshot are carried to the server of the same address (scheme, host,
  port and path, a trailing `/` aside), before that server's own, in order, and sent there. A server removed and not
  added again keeps its queue on disk, sent nothing.
- (N-6 round 2) **Plays kept** (their songs gone) are said again after every completed sync, so the words come after
  the sync's own.
- (N-6 round 2) **One play, sent again only after the wait:** after a send with no answer, that server is sent
  nothing until the wait (30 s) is over, however many plays are counted, syncs complete, or lists change
  meanwhile. A play may count twice on the server; it is never sent at every event.
- (N-6 round 2) **An impossible time:** a play whose time is 0 or less, or more than a day after now, is kept and
  never sent; it is not among the plays whose songs are gone, and the plays after it are sent.
- (N-6 round 2) **A re-match takes a song only when exactly one fits,** under the first key that fits any; two that
  fit both keys keep the play. **Each play goes to its own server** only.
- (N-6 round 2) **Speed** (not locked: a timing row would be the kind LOAD-LOCKS widened): a send reads the oldest
  rows it needs, not the whole queue each time, and the keys a re-match looks up are indexed.
- (N-6 round 3) **A carry is carried once:** the receiving queue records, with the plays it takes, how far each
  donor was carried, so a donor that cannot be emptied (read-only, held) is never carried, nor sent, again. The
  receiving queue records its own address at once, so it can be carried again in the same run. Donors go in the
  order of their numbers (`n2` before `n10`).
- (N-6 round 3) **A held play is looked up before it is sent from memory,** as a play of the file is: re-matched, or
  kept (not sent) when its song is gone or two fit.
- (N-6 round 3) **No write of the queue waits for another writer on the window's thread:** it gives up at once and is
  tried again at the next send, retry, sync or change. Only the last write, when linuxBee closes, waits (2 s).
- (N-6 round 3) **When linuxBee closes,** plays still held are written if the file takes them then. Those it does not
  are lost, and said on the error output only: the window is closing. That is the one way a play is lost.
- (N-6 round 3) **Plays held** are said again after every completed sync; the window clears the words when the count
  is 0.
- (N-6 round 4) **A play the server confirmed is not sent again in this run,** though its row cannot be taken out of
  the queue (held by another writer, read-only). It is remembered as confirmed: passed over by the next send, not
  waiting, not carried. Taking it out is tried again at every send, retry, sync and change of the list, and when
  linuxBee closes. Only a start that comes before the row is out may send it once more.
- (N-6 round 4) **A name used again** (the settings begun anew, the data folder kept) takes its queue back: a donor's
  record that names the receiver is passed over, and stops nothing. A queue emptied by a carry lets go of its own
  records with its plays, in one transaction, so plays handed back to it later are not taken for plays it has had.
- **A crash** after a play is counted loses nothing: the queue is read again at start, and the window sends
  it then, and after every sync and every change of the server list.

- (N-7c) **Known: an id the server no longer has.** Navidrome 0.65.0 answers ok to a play (or a Love) of an id it does not
  have, and drops it. linuxBee looks the id up in its own catalogue, which is as old as the last sync of this run. So a play is
  lost when its id goes from the server after the song was heard and before the play is sent: with the server there, that is
  seconds; with a server that was away and comes back changed, all the plays that waited (SYNC-FIRST is to close that).
  - An id goes when the admin deletes missing files, has them purged, or remaps one, when the database is made anew, or when
    the user loses the library. **A song moved and re-tagged between two scans** has a new id, and its old one stays, marked
    missing: a play of the old id is counted there, and no list shows it. A play sent by its own id (RM-LOOK) too.

## RM-SHOW

(N-5c.) How a remote song is shown where a file's name would be:
- **The player bar** (PB-TITLE): its fallback, before PS-TITLE names the song, is `Navidrome song`, never
  the id. PS-TITLE then gives the catalogue's `Artist - Title` (N-5b round 2).
- **MPRIS** (MP-METADATA): a remote song has **no `xesam:url`**: it is no file, and `navidrome://` is no
  address another program can open. Its title, artists and album come from its catalogue, through the
  playback shell's source (`PlaybackShell::remoteSource()`), as a file's come from the library. One the
  catalogue does not name is titled `Navidrome song`. No value holds the song's id.
- **Not in N-5c:** activating a server's playlist node plays nothing (PS-NODE reads library playlists
  only); the album view's fallback title for a track with no title is its file name, which for a remote
  track is its id (Navidrome sends a title for every song).

## RM-RATE

(N-7a; design 14, section 5.2.) A remote song's rating and Love are the server's, set through `Plays`, the same
persisted queue as the plays (RM-PLAYS): **one queue, one order**, plays and changes as they were made.
- **Rating:** whole stars, 0 to 5; 0 clears. Sent as `setRating` with that number. A half star (3.5), a value out
  of range, a local path, or a song its catalogue does not hold is refused, and nothing is changed or queued.
  linuxBee's half stars are not available for remote songs: that is the loss, said.
- **Love** is the server's star: `star` or `unstar` on the song.
- **Ban** has no server counterpart, and is refused for a remote song.
- **At once:** the catalogue shows the change when it is made, and it is written to the queue before the call
  returns. It is sent as a play is: in order, the same id again when it vanished (matched again, or kept), the
  same change again after no answer, nothing more to a server that refused the key.
- **Conflicts:** a change still waiting is the owner's latest act: a sync that says otherwise leaves the catalogue
  showing the change, and the change is still sent. With nothing waiting for a song, the server's value at a sync
  replaces the catalogue's. Ratings are single values: there is no merge beyond that.
- **A change the file cannot take** (another writer holds it, read-only) is refused whole: it cannot be written just
  then, nothing is shown, queued or sent, and the call says so. It does not wait on the window's thread (RM-PLAYS).
- **Known:** a change the server confirms while a sync is still reading has left the queue when that sync stores, so
  the catalogue can show the older value until the next sync. The server has the change.
- **Not in N-7a:** no command in the window sets a rating or Love. The menus' `track.rate.*` and `playing.rate.*`,
  and a Love command, come with N-7b, after the owner rules whether menu rating comes to local files first.

## RM-REFUSED

(N-7c.) A play, a rating or a Love that the server answers and does not take. Without this one such row holds the plays and
changes behind it for good.
- **A refusal** is Navidrome's own error, but 40 to 44 (RM-AUTH), or a plain HTTP error of 400 to 499 but 401, 403, 408 and 429
  **that Navidrome stands behind** (N-7c round 2): a `ping` right after it is answered ok. What stands before Navidrome sends such errors too:
  Traefik answers 404 to everything while Navidrome's container is stopped, starting or unhealthy. A `ping` with no such answer: none, it waits. One
  refused with 40 to 44: RM-AUTH.
  **Everything else waits,** as no answer does, however often: also 500 and above, and a page that is not Navidrome's (a
  proxy's, a hotel's login page).
- **At the third refusal** the row is **kept, not sent again in this run,** and said: `Navidrome did not take 1 play or rating: it
  is kept, and tried again later`. The rows behind it go at once. It is never dropped. The refusals are
  counted in the row, over restarts; while the file is held, in memory.
- **Sent once more in the next run,** after its first completed sync, in its place. Refused again, it is kept again, at once.
- (N-7c round 2) **And once a day** in a run that lasts: at the first send, or play counted, 24 hours after the last time. No sync is needed for it.
- **It is apart from the plays whose song is gone** (`notSent`): its count is `refusedCount`, said by `notTaken` when it changes,
  and again after each completed sync.
- (N-7c round 2) **What is said is true, and all of it:** a refused play that only memory has is not said to be kept: it is `notWritten`'s ("lost if
  linuxBee closes first") until the file has it. The status bar shows one line for the three counts over all servers (`statusWords`), what may be lost
  first, and takes it away when all are 0, if it still shows it.
- **A refused rating or Love is not shown:** the next sync gives the catalogue the server's value. When it is taken in a later
  run, the sync after that shows it.
- **A newer change wins:** when the owner rates the same song again (or Loves it again), a refused older one is taken out, and
  so is one that is refused with a newer already waiting behind it. The older value is never sent after the newer.
- **A play held in memory** (RM-PLAYS, round 2) is counted and kept in the same way, and written so when the file takes it.
- **The question before a send** (RM-LOOK, `getSong`) that is refused with anything but error 70 counts like a refused send, for a play or a Love in
  the file. One held in memory goes behind the others and is asked for again.
- **A carry** takes such rows along as they are, refused and counted.
- **A carry and the owner's last word:** of one song's ratings (and of its Loves) in the queue and among those carried into it, only
  the latest by its time is kept: an old queue that could not be read at an earlier carry comes in before what was carried then.
  Plays are not touched. (N-7c round 2) It is looked over again, by the songs of the catalogue, after the first completed sync of every run whose file has
  a record of a carry: linuxBee may have been closed between the two. **A change's time only orders changes,** and is never sent: a new one is
  never given a time earlier than one that waits in the same queue, so a clock set back makes no older one the later. **Known:** two queues made by two clocks,
  one of them wrong, are ordered by those. **Known:** the later one sent and gone before the older queue can be read, the older one is sent too.
- **While the file cannot be read** (RM-LOOK) the count is the one last read, and is not said to be 0; a sync does not take the
  waiting changes for ones that are not refused, and a new rating is not taken, for an older one of the song may be there.

## RM-LISTS

(N-8a; design 14, section 5.3, and the rulings of 12-20: the core now, the window in N-8b; the version not sent kept
beside the catalogue, not as a file.) A server's playlists, changed through `Plays` and its one queue (RM-PLAYS):
plays, ratings and list edits go in the order they were made.
- **Which lists:** an owned one. A list the server marks `readonly` (a smart list, another user's) is refused with
  `This playlist is read-only on Navidrome.`; one its catalogue does not hold with `The playlist is not in Navidrome's
  catalogue.`; a song it does not hold with `A song is not in Navidrome's catalogue.` Nothing is changed or queued.
- **An edit** (add, remove, move, rename) is the **whole new list** and its name, shown in the catalogue at once and
  queued with the `changed` the catalogue held for the list. A newer edit of the same list, made before the older is
  sent, replaces it and keeps the `changed` the older began from: only the last list matters. A delete is queued the
  same way.
- **Sending:** `getPlaylist` first, and its `changed` compared with the one the edit began from.
  - **The same:** `createPlaylist` with `playlistId` and every `songId` in order (duplicates kept; the name and an
    empty list go otherwise: round 2, below); or
    `deletePlaylist`. An edit queued behind one on its way begins, once that is sent, from the `changed` the server
    then gives.
  - **Changed meanwhile** (or gone): **the server's list stays.** A replacement is kept beside the catalogue as
    `Name (edited on <this computer's name>, not sent)` (`keptLists`), never as a playlist file: RM-GUARD keeps every
    remote path out of the playlist folder. A delete is dropped. Either is said: `"Name" changed on Navidrome
    meanwhile: your version is kept as "Name (edited on <this computer's name>, not sent)".` or `"Name" changed on Navidrome meanwhile:
    it was not deleted.` Nothing is merged.
- **The file held or read-only** (RM-PLAYS, round 4): an edit the server took is not sent again though its row
  cannot be taken out. A version not sent is never said to be kept before it is: until the file takes it, it waits, and
  is looked at again after the wait. The `changed` the server gave for an edit is remembered in this run when it cannot
  be written, so the next edit of the list is not taken for a conflict.
- **A list's answers are long:** `getPlaylist` and `createPlaylist` give the whole list back, and are read up to 16 MiB,
  as a sync reads them (RM-SIZE). The few KiB a scrobble's answer is held to would leave a list of 100 songs unedited.
- **A sync** with edits still waiting shows them over what the server said, as RM-RATE does.
- **Copy to Navidrome:** a new server list of the songs matching a local list's tracks, by album, disc and track (a
  missing disc is 1; the album artist too, case aside, when both sides have one), in order, queued. The count of tracks with no match is given; none matching is refused with
  `None of these songs is on Navidrome.` Not by MBID: the local library does not keep a file's.
- (N-8a round 2) **What Navidrome 0.65 does** (read in its source, v0.65.0): `createPlaylist` with `playlistId` reads no
  name, and with no `songId` changes no song, and answers ok to both; it drops an id it does not hold, and answers ok. So:
  - **a name** that the answer does not show goes in an `updatePlaylist` of its own;
  - **an empty list** goes as `updatePlaylist` with every `songIndexToRemove`;
  - **the `changed`** after an `updatePlaylist` is read by `getPlaylist`, and taken for ours only when the list is exactly
    the one asked for.
- (N-8a round 2) **Songs whose ids changed** are matched again, as a play is (RM-PLAYS), before a send and when a sync shows
  a waiting edit. **One that is nowhere:** a replacement is not sent short of it: the version is kept, and said (`"Name"
  has songs that are no longer on Navidrome: your version is kept as "...".`). A copy is sent short, and said (`"Name" was
  made on Navidrome without 1 song that is no longer there.`, `... without 2 songs that are no longer there.`); with no
  song left it is kept, like a replacement.
- (N-8a round 2) **Songs Navidrome hides:** `getPlaylist` leaves out the songs whose files are missing just then (a drive
  not mounted), and a replacement would remove them. So before a replacement `getPlaylists` is asked last. When its
  `songCount` is more than `getPlaylist` showed, nothing is written; the version is kept, and said: `"Name" has songs whose
  files Navidrome cannot find just now: your version is kept as "...".` Its `changed` must still be the one expected.
- (N-8a round 2) **An edit never holds the queue back for good.** Error 50 or 10 at once, and any other answer that is not
  an ok at the third try, ends it: the version is kept (a delete is dropped), and said: `Navidrome did not take "Name": your
  version is kept as "...".`, `Navidrome did not delete "Name".` An answer too long or unreadable is an answer; so is a
  plain HTTP error of 400 to 499 but 401, 403, 408 and 429. (N-7c round 2) Such a plain error, one of 500 and above to a write,
  and an answer that cannot be read count only when a `ping` right after them is answered ok by Navidrome (RM-REFUSED): else a gateway's or a
  login page's answer would end an edit that Navidrome never saw. **No answer** waits, as a play does, however often; so do those
  four, and 500 and above but at the write (round 3, below).
- (N-8a round 2) **A copy is made once.** The ids of the server's lists of that name are written to its row before the first
  send; at a later send of the row a list of that name that is not among them is the copy, whose answer was lost.
- (N-8a round 2) **An edit whose answer was lost** is recognised: the server's list is the one asked for. No conflict.
- (N-8a round 2) **A sync that read a list before linuxBee's edit went and stores it after** undoes nothing: the catalogue
  is given the list as linuxBee wrote it, and the next edit begins from that. A list with a `changed` that is not one of
  those before ours is someone else's, and stays as the sync read it.
- (N-8a round 2) **Kept versions** go with the queue to a server added again with the same address.
- (N-8a round 2) **An empty name** (spaces aside) is refused at the call: `A playlist needs a name.`
- (N-8a round 3) **`changed` alone does not say a list is the one the owner saw.** Navidrome does not move it when files
  hide or return, nor for a reorder on its own page, and a sync can put the owner's version under someone else's
  `changed`. **The queued row keeps the list the owner saw** (its name and songs), **and the server's must still be that
  list at the send,** as well as have that `changed`; for a delete too. If not, it is a change there: the version is kept,
  or the list not deleted, and said with the words above. That list follows linuxBee's own writes, a carry, and song ids
  that changed. A row with no such list (made before round 3) is not sent: its version is kept.
- (N-8a round 3) **A list the last sync saw short** (`getPlaylists` counts more songs than `getPlaylist` showed) is not
  edited: refused at the call, nothing changed or queued, with `Some songs of "Name" cannot be found on Navidrome just now,
  so it cannot be changed. Sync again when their files are back, or have been removed for good under Missing Files in
  Navidrome's settings.` (Navidrome keeps a file that is gone as missing until an administrator removes it there; that
  takes it out of the lists.) **It may be deleted:** the owner asked for the whole list to go.
- (N-8a round 3) **After a conflict the catalogue shows the server's list at once,** as `getPlaylist` just gave it (its
  name, songs and `changed`), unless a newer edit of it waits. So for a delete that was not sent.
- (N-8a round 3) **A write that comes out short:** the answer to `createPlaylist` holds the whole list. When it shows fewer
  songs than were sent, the version is kept, the catalogue shows what is there, and it is said: `Navidrome shows "Name"
  without 1 of its songs: your version is kept as "...".`, `... without 2 of its songs: ...`. A copy: as one sent short, with
  the count of all that are missing; nothing is kept, the local list is there.
- (N-8a round 3) **A rename is two requests.** When the first was taken and its answer lost, it goes on from the second.
  When the second is refused, no version is kept, for the songs are there; the catalogue has the old name again, and it is
  said: `The songs of "Old" are on Navidrome, but it did not take the new name "New".`
- (N-8a round 3) **500 and above at the write itself** (the check before it was answered) is an answer, and counts. At the
  check it waits. **The tries are counted in the row,** so a restart does not begin them again; a server added again does.
- (N-8a round 3) **A copy is recognised by its name and its owner:** a list marked `readonly` is another user's (Navidrome
  marks every list so that is not the key's own user's, an administrator's key too), or a smart one.
- (N-8a round 3) **The memory of written lists** is dropped after the next completed sync, so that a server put back from a
  backup is shown by the second sync. **Known:** the moment between the last look and the write.
- (N8A-LOCKS) **`getPlaylist` is the last look.** Before a replacement `getPlaylists` is asked first, for its `songCount`,
  then `getPlaylist`: only that one shows a list put in another order. The count is stored with the list and does not move
  when files go missing, so asking for it first still tells of hidden songs. This replaces round 2's order. A delete asks
  `getPlaylist` only. **Known:** the moment between that answer and the write.
- (N8A-LOCKS) **When only the name is left** (the songs are on the server) only `updatePlaylist` is sent: a list whose files
  are partly missing is not written a second time, and no second version is kept.
- (N8A-LOCKS) **After the third answer to a write that is not an ok** the server is looked at once more, at once: it may
  have taken it and failed after. The list is as sent: taken, nothing said. If not: refused, as before. Never a fourth write,
  also when the file cannot be written meanwhile. Errors 50 and 10 end it with no look. **Known** (round 2): within a run. With
  the file held through all the tries the count is in memory only, and each later run may try three times again.
- (N8A-LOCKS) **A copy with no ok** is looked for by name twice, a wait apart, before it is sent again: a gateway may give up
  before Navidrome has made it. **Known** (round 2): two looks, a wait apart; one made later still is there twice. After a
  copy that was sent again is answered ok it is looked for once more, and when there are several it is said: `"Name" was made
  2 times on Navidrome: the first answer came too late. Delete the ones you do not want.`
- (N8A-LOCKS) **A delete that finds the list gone** is done, whoever deleted it: nothing is said, and a sync that read the
  list before does not bring it back.
- (N8A-LOCKS) **After "did not take" and "did not delete"** the catalogue shows the server's list at once, as after a conflict.
- (N8A-LOCKS) **The server's list after a conflict is remembered** as our own writes are, until the next completed sync: a
  sync that read the list before stores nothing older over it.
- (N8A-LOCKS, round 2) **A list that only looks like our write is never treated as ours.** Only an ok answer, or the very
  list that was asked for, says that it is. So a list with the songs sent, in their order, less some, after a write with no
  ok, is a change like any other: the version is kept, the server's list is shown, nothing is remembered as our own write, no
  edit waiting behind begins from it, and no name still waiting is sent to it. Only the words differ, when this row's songs
  were sent in this run: `Navidrome shows "Name" without 1 of its songs: your version is kept as "...".`, with the server's
  name of the list. It may be our write come out short, or someone else's removal: nobody can tell.
- (N8A-LOCKS, round 3) **The very list asked for, with more songs counted than shown,** is not it: there is a song in it that
  was not asked for, its file missing. (A hidden song of the owner's own would make the list shown shorter than asked, not
  equal.) He may have added it in an edit whose answer was lost, and taken it out again. Refused as a list with hidden songs:
  the version is kept and that is said. The same when a new name is all that seems left. **Known:** a new name that was taken
  with its answer lost, while a song someone else added is hidden, is said as not taken.
- (N8A-LOCKS) **When every song's file is missing** the write comes out short too (the answer shows none and counts them):
  the version is kept, and that is said. **A copy** goes by the count: a song whose file is missing is in the list, so it is
  not said to be gone.
- (LISTS-COUNT) **Only `getPlaylists` counts the hidden songs.** The `songCount` of `getPlaylist` and of `createPlaylist`'s
  answer is the number of songs shown (v0.65.0: `model/playlist.go:72-85`). Nothing is decided by it. So:
  - **a copy whose answer shows fewer songs than were sent** is counted by one `getPlaylists` more. When that is not
    answered it cannot be told which: `"Name" was made on Navidrome, which shows it without 1 of its songs.`, `... without 2 of
    its songs.`;
  - **after a conflict or a refusal** the list shown is marked as short (and its next edit refused at the call) by
    `getPlaylists`' count. A delete asks for none: it is then told at the next sync.
- (LISTS-COUNT) **No count told** (or the list not named) by `getPlaylists`: the very list asked for, with a `changed` that is not
  ours, is not called taken. It is a change there: the version is kept and said. Navidrome always tells one.
- (LISTS-COUNT) **The count and the songs are of one state of the list:** when `getPlaylists` and `getPlaylist` give the list
  another `changed`, both are asked once more; when they differ again, the count is one that was not told. No request more
  when nothing moved. A write of linuxBee's that lands between the two, long after it gave up on it, is seen so.
- (LISTS-COUNT round 2) **Which new list of its name is the copy,** when the copy's answer was lost. Each new one is looked at, by one
  `getPlaylist`, a single one with the right count too. It is the copy when:
  - **it holds every song sent,** in any order and whatever else is in it: the owner may have changed it meanwhile. If it was his own after
    all, it holds all he asked for, and no other is made;
  - or it holds only songs that were sent, in their order, and not all: a copy that came out short, said as one. An empty list is not
    taken for one; when every song sent has left the server, two new empty ones are, and no third is made.
- (LISTS-COUNT round 2) **Any other new list of that name may be the copy, changed, or the owner's:** that cannot be told. The copy is made
  again, and that is never left unsaid: `"Name" was made on Navidrome. Another new list of that name is there too: look which one you want to
  keep.`, `... 2 other new lists of that name are there too: look which ones you want to keep.` The same when a list beside the copy could not be
  looked at after a second send. Several that are the copy: `"Name" was made 2 times ...`, as before; (HELD-PLAYS)
  but only when it was sent more than once: after one send the other may be the owner's, or a gateway's, and the new words are said.
- (LISTS-COUNT round 2) **A look at such a list that fails** is made again after the wait, and is no refusal of the copy. After three it is a list that
  cannot be told: it holds back nothing behind it.
- **Known:** a copy the owner made shorter is said to lack songs that are "no longer there", though he took them out. When linuxBee closes
  after a short copy was confirmed and before it was counted, nothing says which songs it lacks. (HELD-PLAYS) When the look after a second send
  fails itself (`getPlaylists`), a second copy is not said. With every song gone and an empty list of the owner's beside the copy, a third
  empty one can be made, and his is counted among "made 3 times". A list of the owner's that holds the copy's
  songs is counted among "made 2 times", after a second send. A copy sent once and made twice by a gateway, when the look at one of the two
  fails: nothing is said.
- (LISTS-COUNT) **One version is kept for one edit:** when its write came out short, its version was kept then, and its name's
  answer is lost with songs hidden, nothing is kept or said a second time.
- (LISTS-COUNT) **An emptied list that still has songs** when it is read after the write (someone put one in between) is said:
  `"Name" was emptied on Navidrome, but songs were added to it meanwhile: it still has 1 song.`, `... it still has 2 songs.`
- (LISTS-COUNT) **Known:** a write that lands on the server long after linuxBee gave up on it (a gateway that holds requests
  open; a stock Navidrome 0.65 waits 15 s for its database, and ends the write when the connection closes) can leave a second
  copy that no look sees. More than 50,000 songs in one list are refused by Navidrome: the version is kept, and said.
- (N8A-LOCKS) **An edit made while another write of the same list is on its way** began from linuxBee's own last version,
  also when the queue's file was held and has been written since: it is no conflict.
- (N8A-LOCKS) **No answer** is also a redirect, and an answer that was cut: these wait, as a play does.
- (N8A-LOCKS) A file with no `playlists` table shows no list; a version is kept in it all the same.
- (BUSY-LOOK) **Known, of N8A-LOCKS:** a write of linuxBee's that never reached the server, and someone else then taking songs
  out of that list with the order kept, look like a write that came out short. His version is kept and it is said as short;
  no song on the server changes, but a new name still waiting goes to their list.
- (BUSY-LOOK) **Known, of N8A-LOCKS:** "never a fourth write" holds within a run. With the file held through all three tries
  the count is in memory only, so after a restart the write can be tried again.
- **Not in N-8a:** no command in the window; N-8b brings the editing commands on an owned remote list, the kept
  versions shown in the node with their actions (send as a new list, discard), and "Copy to Navidrome".

## Not in this version

- Playing, offline copies, write-back, the window and the keyring: N-2 to N-9.
- Folder browsing (`getIndexes`, `getMusicDirectory`): the ID3 endpoints are used.
- More than one library on the server (`musicFolderId`): all the user can see is one catalogue.

## RM-REACH

(N-9d; design 14, section 3.4, and the rulings of 12-24.) Whether a server is **not reached**, and the trying again.

- **Not reached:** the last request of this run got **no answer**: no connection, nothing in time, or a gateway's 502, 503
  or 504. A sync (`SyncReport::noAnswer`), a check, and what `Plays` sends tell it. A sync's words do not: a server that is
  off is `The connection to Navidrome was lost.`, one that is silent `Navidrome did not answer.`, and both got none. Never before anything was tried, and nothing of it
  is kept over a start.
- **Any answer of Navidrome's clears it at once,** a refusal of the key included: that is a state of its own (RM-STATE).
- **The try:** while a server is not reached it is sent one `ping` (RM-CHECK's request) a minute, one at a time, and
  nothing else is sent on this account. An answer that is not Navidrome's (a proxy's page) is not its answer: it stays not
  reached. **None is sent** to a server that is reached, that refused the key, or that is not in the snapshot; with none
  not reached no timer runs.
- **When it is back** (it answered and takes the key), by the try or by any other request:
  - a check or sync that got no answer is made again, once; one that had completed is not;
  - the plays that wait are sent: after that sync, or at once when this run has completed a sync already.
- **When the try is refused:** the server is marked refused, that is said (`Navidrome refused the key.`), and neither a sync
  nor another try follows: each refused key counts towards Navidrome's lockout. The same when a play was refused,
  also by a server that had answered until then (N-7c): `keyRefused` comes at the first refusal, once.
- **It shows nothing yet:** the line on the node and the greyed songs are N-9c's.

## RM-HELD

(HELD-START.) A `remote.db` that **another program holds** at the start, or as a sync is to be stored. Before, nothing of that
server was synced for the whole run, and so none of its plays sent (RM-PLAYS), and the window stood still for 5 s at each try.

- **Opening asks for no write when none is needed:** a file with all its tables and columns, of version 2 or above, is opened
  though another program is writing to it, and its songs are shown at once. Only an older file, or a new one, is written to.
- **No wait on the window's thread is longer than half a second.** (HELD-START round 2)
  - As a sync is stored: half a second, once, however many songs. A store's pages stay in memory until its commit; written out earlier, each row would
    wait for a reader anew. A writer at that moment is waited for as long: it is the price of a sync that is not lost.
  - At an open, and at the look whether a sync could be stored: a tenth of a second. linuxBee's own reads on the player's threads are not another program.
    A file held for only a moment as linuxBee starts may so be said to be in use; it is looked at again 30 s later.
  - Several files are looked at one by one, with the window's other work between.
- **The window says it once:** `Navidrome (<host>): The catalogue is in use by another program, and is tried again.`
- **It is looked at again** every 30 s, and that asks the server nothing: whether the file can be opened, and written to. Then
  the node shows its songs, and the sync that was asked for is made. `synced()` comes for that sync too.
- **No sync is begun** while the file cannot be written: it would read the whole server to store nothing. One that began before
  the file was held stores nothing (`SyncReport::notStored`), and is made again when the file is free: 30 s after it at the earliest, and
  twice as long after each further one in a row, to half an hour, since each read the whole server. A sync that was stored, or a refresh by hand,
  begins again at 30 s.
- **The file is made only where there is none,** here as in RM-LOOK: one that another program makes in the same instant is opened, never
  emptied (it may hold a queue).
- **A file that was there in this run is not made anew** (RM-LOOK's rule, for the catalogue): its drive may have gone since, and a new file would be under
  its mount point. Each `Catalogue` keeps the one path at which it found or made a file, and nothing else, through a failed open; for another path it
  counts for nothing. `The catalogue is not there just now, and is tried again.`
- **A file that cannot be read or written any more** (its drive was pulled out or came back over another file, its bytes are damaged) under an open catalogue is
  closed, and opened again by the same look: `The catalogue cannot be used just now, and is tried again.` A full drive, or a row the file refuses, is no such failure.
- **A failed read is never "none":** the node on show keeps its songs, and the navigator its count and playlists, until the file can be read. Another node
  of that server opened meanwhile has nothing to show; the status bar says why, each time one is opened.
- **A sync that could not be stored so** is made again by itself once, when the file can be opened. If that fails too, it waits for a refresh by hand: each one
  reads the whole server.
- **A damaged file is never replaced,** and no sync is stored in it once it is known to be damaged. Its queue goes on as long as that can be read and written: plays
  counted meanwhile are put into it, sent and taken out (RM-PLAYS). Plays may be waiting in it. `The catalogue is damaged. Plays may be waiting in it, so linuxBee makes no new
  one: <path>`, said once. One that does not open is looked at again every 30 s (an open and one short read), so a good copy put back is taken up. One that
  opens and cannot be read right after is not looked at any more in this run: a refresh by hand does. Moved away by the owner, a new one is made
  at the next start. Plays counted meanwhile are held, and sent by their own ids (RM-LOOK).
- **Known:** plays waiting in a damaged file cannot be saved out of it by linuxBee. The owner moves the file away and starts linuxBee again: a new one
  is made, and those plays are not sent.
- **Known** (HELD-START round 2): a node that is left and opened again while its file cannot be read is empty, and says why. Its last list is not kept: that would be
  every server's whole catalogue in memory, for the one time that a file is lost. With the server's folder gone linuxBee showed the songs here before HELD-START, out of the file it still had open.
- **Any other failure to open** (no permission) is said with its own words, once, and looked at again the same way.
- A server that refused its key (RM-STATE) is asked nothing when its file is free; its node shows its songs. One that is no longer
  in the list is not looked at. A sync asked for by hand meanwhile looks at once, and says the same words.

## RM-LOOK

(BUSY-LOOK.) A look into `remote.db` that **fails** (another program has the file locked, the disk does not read) is not an
answer of "nothing there".
- **A song is looked for by several keys in turn** (RM-PLAYS, RM-MBID). When one look fails, the search ends: no later key
  decides, no other song is taken, nothing is marked as gone, and nothing is said to be. The same for the songs of a list's edit,
  for "has the catalogue any song", and for reading the queue itself.
- **Then nothing is sent to that server,** neither from the file nor from memory (a play held there is younger than those in the
  file), and it is tried again after the wait (30 s), like a server that is not reached.
- (BUSY-LOOK round 2; HELD-PLAYS) **That wait is 30 to 45 s,** another length each time, by a precise timer: a program that locks the file
  in step with the clock is not met at every try.
- (BUSY-LOOK round 2) **"Is the file there" is a look too.** It is not there only when the system says so. A folder that may not be
  entered is a failed look: nothing is sent out of order, a play the server confirmed is not forgotten, and what waits is as it was
  last read. A file is made only where there is none, never over one.
- (BUSY-LOOK round 2) **A play held in memory is sent by its own id** once five waits in a row have ended in a failed look (two and
  a half to four minutes): the file may not be readable again in this run, and the play would be lost with it. The server is first
  asked whether it still has that id (`getSong`), for it takes a play of an id it does not have and drops it:
  - it has: the play is sent, with its own time. No key is looked by, so no other song can be meant;
  - it has not (error 70): the play stays held, is not asked for again until a sync has completed (HELD-PLAYS), and holds no other back;
  - no answer: asked again after the wait. Written into the file meanwhile: it is that row's, and goes in the file's order.
  Each time the file is tried first; one look that succeeds ends this. Only plays are ever held in memory: a rating, a Love or a
  list's edit that the file does not take is refused at the call.
- (HELD-PLAYS) **A file that was there earlier in this run and is not there now** (its drive went away) is a failed look, not "no file". And
  **no new one is made in its place** while linuxBee runs: under the mount point it would be hidden when the drive comes back, with the
  plays in it. They are held in memory, said, and written into the file when it is back, or sent by their own ids as above. A
  rating, a Love or a list's edit is refused at the call. Only when linuxBee closes is a file made there for them.
- (HELD-PLAYS) **A confirmed play is forgotten only when its row was taken out,** known by its number and its time: another file in that place
  may have another play under the same number.
- (HELD-PLAYS) **The server is asked first (`getSong`) whenever no look was made** for a play or a Love: there is no file, or its catalogue has
  no song. What it says it has not is kept and said (RM-PLAYS), and not sent until a sync has completed, though linuxBee's older
  catalogue still has that id. With a look made nothing is asked.
- (HELD-PLAYS) **A question that is not answered well** (another error, a gateway, none) gives the next held play its turn; it is asked again after.
- (HELD-PLAYS) A file made through a link is the owner's alone (0600) as any other.
- **Known:** closed with the drive away, the plays are written under its mount point: saved, and sent when linuxBee next runs with it
  away. The same for plays of a run that was started so. Nothing is said of it at the close: only plays that could not be saved are.
- **Known:** a `remote.db` deleted while linuxBee runs is made anew at the next start: until then plays go by their own ids, and ratings and
  edits are refused.
- **Known:** such a play goes before older ones in the file. Navidrome counts plays and keeps the latest time (v0.65.0
  `persistence/sql_annotations.go:166-187`), so nothing there differs by it.
- **Known:** a play held in memory is still lost when linuxBee closes before the five waits are over, before the server
  answers, before any sync has completed in this run, or when the server no longer has its id; it is then said on the error output.
- A table or a column that an older file does not have is not a failure: it holds nothing. Which columns the queue has is
  itself a look: when it cannot be told, no row is read as one that lacks them.
- **The keys of a row are looked for in one state of the file:** another program's write lands before all of them or after.
- **A carry** (RM-PLAYS) takes nothing from a queue it could not read whole; it is tried again at the next.
- **What waits is not listed as empty** while its file cannot be read: it is as it was last read in this run. **Known:** never
  read in this run, it is listed as empty.
- **Known:** a `remote.db` changed by hand so that its column is named `MBID` in capitals is not opened.

## RM-MBID

(N-9a; design 14, section 4.4.) A song's `musicBrainzId` is the MusicBrainz id of its **recording**. The same recording
on an album and on a compilation is two songs with one id, so the id names a song only when one song has it.

- **Stored** by a sync with the song (`songs.mbid`), as sent. Absent or empty: the song has none. It is no field of
  RM-TRACK: nothing shows it.
- **A waiting play or change keeps it** beside its other keys (`pending.mbid`), as it was when it was queued, through
  memory and through a carry.
- **A vanished id** (RM-PLAYS) is looked for by it first. Exactly one song has it: that song. None or several: the other
  keys decide, as before. A row or a song with no recording id matches nothing by it. (BUSY-LOOK) **A song known to be
  another recording is not taken by the other keys:** when both have an id and the two differ (case aside), the play or
  change is kept, as when no song fits.
- **An older `remote.db`** (schema 1) is brought to 2 when the catalogue is opened, in one transaction: the columns are
  added and nothing else changes. Every waiting play and change stays, in its order, with its kept mark, its value, its
  songs and its base; so do the songs, the lists and the records of carries. If it fails, the file is as it was.
- **A queue is read whatever its age.** A column an older file lacks reads as no value (`kind`: a play). A file that
  cannot be brought up now (held, read-only, a removed server's) is never taken for an empty queue: what waits in it is
  listed, counted and carried.
- **A newer file** (a version above 2) keeps its version.
- **Not in N-9a:** Copy to Navidrome by recording id. The local library does not keep a file's MusicBrainz id.

## RM-PIN

(N-9b1; design 14, sections 4.1 to 4.4, and the rulings of 12-24.) An album or a playlist of a server kept on this
computer, by `Pins`: the pin, and a whole copy of each of its songs.

**The copies**
- **Where:** (N-9b1 round 3) pins and copies belong to a server's **address**, not to its name (`n1`):
  `<data>/remote/kept/<hash>/`, with `kept.db` (the pins, what each holds, what each copy is named, and the address) and
  `files/` (the copies, and nowhere else). `<hash>` is the SHA-256, in 64 lowercase hex digits, of the address as text:
  `https://music.example.org:443/navidrome` (scheme and host in lower case, the port always, no `/` at the end). **It never
  changes:** a later version that made another text of an address would lose sight of every copy.
- (N-9b1 round 3) **The catalogue,** `<data>/remote/<key>/remote.db`, is read and never written, and only at a pin and after
  a sync: whoever holds it holds up no copy, and `Pins` holds up no play. **No text of the server's is in a file's name:** a song id is
  opaque (RM-URI) and never part of a path. The name is linuxBee's own, kept in `kept.db`; its suffix is one of `flac`,
  `mp3`, `ogg`, `opus`, `m4a`, `aac`, `wav`, `aiff`, `aif`, `wma`, `ape`, `wv`, `mpc` when the song's is (case aside), else
  there is none.
- **Links:** a `files/` that is itself a link is not used: a pin is refused with `The folder for kept songs is a link, and
  is not used.` An entry of `files/` that is a link is no copy: it is not opened, and is removed as a link, never followed.
- **What is not linuxBee's stays:** a file in `files/` that `kept.db` does not name is never removed or replaced.
- **Each is the original,** `stream` with `format=raw`, a form POST with the key in its body (RM-SECRET). It is written
  under another name and takes its own only when its length is the song's `size`. A half copy is never opened.
- **One fetch at a time.** (N-9b1 round 2) After one that breaks off its server is asked nothing for 30 s, other servers are,
  and **that song waits longer each time:** 30 s, then double, to an hour at most; (N-9b1 round 3) a start begins anew, and a sync
  only when the song's `size` changed. One damaged file on the server is so not asked for 2,880 times a day.
- (N-9b1 round 2) **No song holds the others back:** a fetch that brings less than 64 KiB in three time limits (30 s) is broken
  off, though bytes come; (N-9b1 round 3) so is an answer that is not 200, at its head: it may have no end; and a copy that cannot be made or take its name (what is at the name cannot be removed) is a
  fetch that broke off, said once: `A kept song could not be written: ...`. A write that fails is still the drive's: nothing is
  fetched for the wait. A song that comes with another length
  than its `size`, or that the server says it has not, is not asked for again before the next sync. A refused key (RM-AUTH)
  asks that server nothing more. A song with no `size` is not fetched.
- **A song in two pins is one copy,** and goes with the last of them.

**The room**
- **The cap:** 20 GB (20 x 10^9 bytes) for all servers' copies together, those of removed servers too, and counting what
  is pinned and not fetched yet. A pin that does not fit is refused, whole, with the room it needs and the room left.
  **No copy is ever removed to make room.**
- **The drive:** a pin must also leave 1 GB of the drive free, or it is refused the same way: `remote.db`, with the plays
  that wait, is on the same drive. Before each fetch the drive is asked again; without the room nothing is fetched, that is
  said, and it is tried after the wait. (N-9b1 round 3) A song too big for the drive holds back no other, of its server or of
  another. A write that fails leaves no half copy.
- **The numbers** are in GB (10^9), one decimal, and below 1 GB in whole MB (10^6); a need is rounded up, what is left down.

**After a sync** (`catalogueSynced`, with its report)
- **A song whose `size` changed** is fetched again. The old copy is used until the new one is whole.
- **An album's or a list's new songs,** (N-9b1 round 3) and those that come under a pin again, are fetched, in order, as
  long as they fit; those that do not are said, and looked at
  again after the next sync.
- (N-9b1 round 4) **Only this address's catalogue is news** (RM-STORE). One of another address, or with none, moves nothing, and no pin is taken
  from it: `Navidrome's catalogue has not been read from this address yet.` One that cannot be read: `Navidrome's catalogue could not
  be read just now.`
- (N-9b1 round 4) **Only the proof below moves a copy to another id.** A pass that held its removals took no id away. A look that failed is no
  news at all (RM-LOOK): nothing is changed, marked or said.
- **A vanished id** is looked for as RM-PLAYS and RM-MBID do. (N-9b1 round 2) **A match alone never gives a copy away:** a song
  whose drive is not mounted on the server has vanished too, and the same recording on another album then fits it. The copy
  becomes the found song's only when every pin that holds the song now holds the found one, and the recording ids are the
  same (case aside) or, one of them missing, the titles are. (N-9b1 round 5) And only when the copy is **the very same file** (its `size`):
  another release of the recording is another file, and Navidrome can put two releases under one album id. A song that has no copy yet
  may follow freely. Otherwise the copy stays, as of a song that left the server.
- (N-9b1 round 6) **A copy that cannot be found just now is not one that never was.** `files/` may be away for a sync (its drive not mounted, the
  folder moved). A song whose copy was named in `kept.db` and is not found is held to the size its copy should have, in the rule above and in the next
  one; when that size is not known, to none. Only a song that never had a copy follows freely. `files/` deleted for good looks the same:
  every pinned song the server has is fetched again.
- **Known,** with `files/` deleted for good and the songs encoded anew under new ids: the old rows stay until the unpin, are said to have copies that stay,
  though there are none, and count against the cap at a pin. A sync cannot tell that from a folder that is away, and one that is away must go on counting.
- **Known:** linuxBee stopped between a file's name and the table, and `files/` away at the very next start and sync: that copy counts as never made, and
  can be lost to another release.
- **Known** (N-9b2): the same id encoded anew on the server while `files/` is away, then a second sync: the old copy is replaced by the new file, as
  it would be with `files/` there.
- (N-9b1 round 5) **What a copy is found again by** (album, disc, track, title, recording) changes only when the catalogue's song of its id is that
  very file, or there is no copy yet. A catalogue can still hold another server's words for that id (a `remote.db` with no address,
  its first pass held).
- (N-9b1 round 4) **An album is never followed by its name,** not with its artist either: two releases of one album have both, and one of
  them may be away on the server for a while. Only when all its songs moved to one album, each under its own id or as the very same file (its
  `size`). **Known:** an album whose ids and sizes both changed (moved and re-tagged between two scans) is marked `gone`, keeps its
  copies, and is pinned anew by hand. (N-9b1 round 5) Any song that was both renumbered and changed in `size` is fetched, and its old copy stays until
  the unpin: a pinned library moved and re-tagged between two scans takes up to twice its room till then, and near the cap the new songs
  wait (said). Room is lost and no copy; an unpin and a new pin gives it back.
  The same for every song whose id changed, for an owner who sees only part of Navidrome's libraries: all his passes are held.
- **A song that left the server** and is not found again **keeps its copy** until its pin goes, and is said once: (N-9b1 round 5)
  `1 kept song is gone from the server or was replaced there. Its copy stays until you unpin it.` Navidrome (read in v0.65.0) leaves a song whose file is missing out of its answers and
  its count alike, so a drive not mounted there looks like a whole, honest sync with fewer songs: just when the copies are
  wanted most. When the song comes back its copy is there, and nothing is fetched.
- **A sync removes a copy** only when its song is still on the server and no pin holds it any more: it was taken out of a
  list. That needs proof: the sync completed, held no removal back (RM-SYNC), and read at least one song. With no such
  proof nothing is removed, though new songs are still fetched.
- (N-9b1 round 3) **A catalogue that is missing, cannot be read now, or holds no song is no news:** nothing is marked, said
  or removed. It is read in one state: another program's sync lands before all of it or after. Without the proof above
  nothing is marked `gone` either.
- **An album or a list that is gone** from the server keeps its pin and its copies, marked `gone`, until it is unpinned.

**What holds it together** (N-9b1 round 2)
- **`files/` away for a moment,** or a stop between a file's name and the table: a file of the wanted length at a copy's name is
  the copy, with no fetch.
- **Unpinned while `files/` is away:** the table goes on naming the files, and they are removed once it is there again. **Known:**
  a new `files/` made meanwhile ends that.
- **Many songs are one write** to `kept.db`, in an unpin and in the looks at a start: the window waits for them.
- **No sum of sizes,** the server's or the table's, passes what a number holds: such a pin does not fit.
- (N-9b1 round 3) **A `kept.db` that cannot be read is no news either:** held by another program, damaged, of another address,
  or gone or empty while `files/` holds copies. Nothing is fetched, removed or written there, a pin is refused, and that is
  said once a run: `The kept songs could not be read: ...`. **It is never begun anew over copies.** It is looked at again after
  the wait, with no sync.
- (N-9b1 round 4) **While the list of a server in the settings cannot be read, no pin is taken,** of any server: how much room is left is not
  known. `The room the kept songs take could not be read: ` and that server's host. **A removed server's** counts by the sizes of
  linuxBee's own files in its `files/`; when those cannot be told either, the words end with that folder.
- (N-9b1 round 4) **A sync goes on without the room:** ids, names, marks and what left a list. New and grown songs are not taken on, and that is
  said once a run: `New songs are not kept. The room ...`. They are looked at again after the next sync.
- (N-9b1 round 4) **No fetch passes the cap:** what was not counted (a removed server's pins, its list not read) waits for room when it is back.
  That is told before each fetch by the sizes of the files alone, all servers': no list is opened for it, so one that is held or damaged
  holds no other server's songs up. Half copies do not count; copies that no list names do, here. When a `files/` cannot be listed, nothing is fetched, and it is asked again after the wait.
  (N-9b1 round 5) The file a song's fetch replaces does not count against it, damaged or not.
- (N-9b1 round 5) **What keeps pinned songs from being fetched is said, once a run each:** the cap, when nothing else is left to fetch: `The room for
  kept songs is used up: pinned songs are not being fetched.`; a `files/` that cannot be listed or used, with that folder: `Pinned songs are not being
  fetched. The room the kept songs take could not be read: ...`. A changed cap asks for the next fetch at once.
- (N-9b1 round 4) **A held file is not waited for long:** a copy asked for by the audio side, some 50 ms, then the stream is taken; on the
  window's thread half a second, once a file and not at each read.
- **Known:** the cap can be passed when the folder of one address alone is on a drive that is away; a `kept.db` changed by hand; two
  entries of one address, one with an old catalogue, fetch and remove a song in turn.
- **Known:** copies that no `kept.db` names (a stop between a file's name and the table is found again; one put back from a
  backup may name fewer) stay, are not counted, and are never removed.
- **Known:** the flush of a song to the drive (some 100 ms for 500 MB on a fast one) is on the window's thread. Error 40 from
  a server's own failing database stops its fetches for the run, as a refused key does.

**Servers**
- (N-9b1 round 3) **`Pins` is given every server of the settings** (`ServerList::everyServer`). One whose key cannot be read (a
  locked keyring) has an empty key: it is asked nothing, its pins are shown, and **its copies are given.**
- **Removed** in Preferences: its pins and copies stay, and count, and are given again only when its address is added again.
- **Added again** with the same address, under whatever name: all of it is there at once. Nothing is moved, fetched or counted
  twice. A name that is another server's now has nothing of the old one's.
- **An address that changes** (`http` to `https`, another host name) is another server: the old copies stay and count.

**Not in N-9b1:** a copy played by the engine, and the library kept out of `<data>/remote/` (N-9b2); the commands and the
node (N-9c); the streamed copies.

## RM-KEPT

(N-9b2; design 14, section 4.5, and the rulings of 12-24.) What the rest of linuxBee does with the copies of RM-PIN.

**Playing**
- **A song with a whole copy is opened as that file,** by the source the engine has (RM-PLAY): the server down, its key not
  read (a locked keyring), or refused, makes no difference, and nothing is asked of it, the prefetch of a next song included. It
  is gapless and seekable as a local file is. Its tags and its length still come from the catalogue.
- **The copy is asked for at every start of ffmpeg** (a play, a seek, a next file), so one that goes meanwhile is not
  opened again: the song goes on from the server.
- An answer that is not the absolute path of a file that is there is no copy: the relay's address, as before.
- **A play of a copy is a play of the song:** counted and sent as RM-PLAYS says.

**No file of the library**
- **A kept copy is told by its place, and by nothing else:** a path in `kept/<64 lowercase hex digits>/files` (RM-PIN, where),
  and that folder. No setting names it, so every profile's copies are known, and the command line knows them. **A
  `kept.db` that is gone or damaged changes nothing:** the copies are then in no list, and must not become the library's.
- (N-9b2 round 2) **Who only asks goes by the text; who writes or walks looks where the path leads.**
  - `isKeptCopy`, and so `claimsRemote`, judges the text of the clean path and never looks at the drive: they are asked for every path that is
    played, shown, scanned or put in a list, on the window's thread too, and a drive may answer late.
  - A tool about to write, move, remove or trash asks where the path leads (`leadsToKeptCopy`; for a name that is itself made, moved or
    removed, `liesInKeptCopies`): saving tags, undo, the trash, Convert's destination, Organise's file and its target, the making of a library
    file, and `linuxbeectl`'s arguments. **Only to decide:** the path worked on stays the one given.
  - A walk resolves the folder it is given, and a folder `files` it meets.
- (N-9b2 round 2) **Organise asks of the target the template built,** not of the target folder alone. Such an entry has `remote` set, no target, and is
  skipped with the guard's words.
- **`claimsRemote` is true for it,** so every guard of RM-GUARD refuses it, with the same words: no tag is written, undone,
  organised (out of the folder or into it), converted (from it or into it), trashed, or put in a local playlist, and the
  library takes no row for it. This is the one absolute path that a guard refuses. `isRemote` stays false: it is no track.
- **The search for music, the count of unreadable names, and the folder monitor** do not go into such a folder, whether a
  parent is a library folder, or the folder itself is one, or a link to it is. (N-9b2 round 2) The sweep of a scan (L-SETASIDE) neither. The folder
  monitor does not watch `kept/<64 hex digits>` itself: `kept.db` is written there. So a fetch wakes no scan.
- `Pins` (RM-PIN) is what writes and removes there; it asks no guard.

**Known** (N-9b2 round 2)
- A link the owner makes to one copy, in a folder of his own, is a file of his folder: it is listed and played, and the link can be moved or
  removed. No tag is written through it.
- A song added by hand through a link to `files/` becomes a row of the library. No tool changes it.
- A bind mount of `files/` under another name leads to itself, and is not told from a folder of his own.
- `remote.db` is written at each sync and play. With the data folder below a folder that is monitored, that wakes a scan of it. (The default
  data folder is in a hidden one, which is not watched.)

**Not in N-9b2:** the window's wiring and commands (N-9c).
