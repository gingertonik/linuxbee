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

## RM-STORE

One server's catalogue is one SQLite file of its own, never the library's file: the songs, the
albums, the playlists with their songs in order. It also holds, in later packages, what is waiting
to be sent and the pins. Opening a file that does not exist creates it and its tables.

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

`start()` returns at once; the report comes from the event loop as `finished`.

## RM-AUTH

Every request carries `apiKey` and none of `u`, `p`, `t` or `s` (Navidrome answers error 43 to a
mix); `c=linuxBee`, with no version in it, so that the server keeps one player for it; `v=1.16.1`;
`f=json`; and the header `User-Agent: linuxBee/<version>`.

When the server answers error 40, 43 or 44, the sync stops at once with "Navidrome refused the
key.", and from then on that Sync asks the server nothing: each `start()` answers the same at once.
Five failed logins in 20 s lock the user out of his own server for 20 s, the right key included, so
a refused key is never tried again by itself; a new key makes a new Sync.

## RM-TIMEOUT

A request with no answer within 10 s (or the time `setTimeoutMs` set) ends the sync with
"Navidrome did not answer.", and stores nothing.

## RM-ONLY

When the environment holds `LINUXBEE_REMOTE_ONLY` (a list of hosts, by commas), the client reaches
those hosts and no other: an address with another host ends the sync before any connection, with
words naming the host. The tests set it to `127.0.0.1` for every test, so that no test can reach a
real server, whatever is in the keyring of the one who runs them.

## RM-HTTP

Plain `http` is allowed only to loopback (`127.0.0.0/8`, `::1`, `localhost`) and to the tailnet
(`100.64.0.0/10`, `fd7a:115c:a1e0::/48`, and names ending in `.ts.net`), whose traffic WireGuard
encrypts. Any other address must be `https`; an `http` one ends the sync before any connection with
words saying https is needed. No other scheme is accepted.

## RM-SECRET

The API key is never written anywhere by this subsystem: not to the catalogue's file or anything
beside it, not to any message, warning or error text, not to a report. A request is never logged
with its query.

## Not in this version

- Playing, offline copies, write-back, the window and the keyring: N-2 to N-9.
- Folder browsing (`getIndexes`, `getMusicDirectory`): the ID3 endpoints are used.
- More than one library on the server (`musicFolderId`): all the user can see is one catalogue.
