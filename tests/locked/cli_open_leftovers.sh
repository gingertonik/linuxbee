#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# L-OPEN-LEFTOVERS and Y-LEFTOVERS (fix-h2a2c): a command that opens the library to write removes
# the half-made copies linuxBee left beside it and says so on standard error; one that only reads
# removes nothing. The application does both, for the library and for the playlists. Everything
# happens in folders of this test's own.
# Usage: cli_open_leftovers.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA and LINUXBEE_APP set)
set -u
bin=$1
app="${LINUXBEE_APP:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-openleft.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/lib" "$work/nothing"
now=2026-11-13T12:00:00Z
lib="$work/lib/library.db"
"$bin" library --db "$lib" scan --now "$now" "$work/nothing" > /dev/null 2>&1 || fail "the library could not be made"

# A read: nothing removed, nothing said.
printf 'half' > "$work/lib/.lbcopy-AbC123"
printf 'half' > "$work/lib/.lbcopy-AbC123-journal"
"$bin" library --db "$lib" count > /dev/null 2> "$work/err"; rc=$?
[ "$rc" = 0 ] && [ ! -s "$work/err" ] && [ -e "$work/lib/.lbcopy-AbC123" ] && pass read-leaves || fail "read-leaves rc=$rc [$(cat "$work/err")]"

# A write: both removed, and said.
"$bin" library --db "$lib" scan --now "$now" "$work/nothing" > /dev/null 2> "$work/err"; rc=$?
want=$(printf 'linuxbeectl: removed 2 half-made files linuxBee had left beside the library:\n  %s\n  %s' \
    "$work/lib/.lbcopy-AbC123" "$work/lib/.lbcopy-AbC123-journal")
[ "$rc" = 0 ] && pass write-rc || fail "write-rc rc=$rc"
[ "$(cat "$work/err")" = "$want" ] && pass write-said || fail "write-said [$(cat "$work/err")] want [$want]"
[ ! -e "$work/lib/.lbcopy-AbC123" ] && [ ! -e "$work/lib/.lbcopy-AbC123-journal" ] && pass write-gone || fail write-gone

# One.
printf 'half' > "$work/lib/.lbcopy-Zz9Zz9"
"$bin" library --db "$lib" scan --now "$now" "$work/nothing" > /dev/null 2> "$work/err"
want=$(printf 'linuxbeectl: removed 1 half-made file linuxBee had left beside the library:\n  %s' "$work/lib/.lbcopy-Zz9Zz9")
[ "$(cat "$work/err")" = "$want" ] && pass one-said || fail "one-said [$(cat "$work/err")] want [$want]"

# The application: the library's folder and the playlists.
b="$work/box"
mkdir -p "$b/config" "$b/data/linuxbee/playlists/Rock" "$b/cache" "$b/tmp"
blib="$b/data/linuxbee/library.db"
"$bin" library --db "$blib" scan --now "$now" "$work/nothing" > /dev/null 2>&1
printf 'half' > "$b/data/linuxbee/.lbcopy-AbC123"
printf 'half' > "$b/data/linuxbee/playlists/.lbsave-ab12cd"
printf 'half' > "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz"
printf 'keep' > "$b/data/linuxbee/playlists/.lbsave-AB12CD"
XDG_CONFIG_HOME="$b/config" XDG_DATA_HOME="$b/data" XDG_CACHE_HOME="$b/cache" TMPDIR="$b/tmp" timeout 30 "$app" --screenshot "$b/w.png" > /dev/null 2> "$b/stderr"; rc=$?
[ "$rc" = 0 ] && [ -s "$b/w.png" ] && pass app-starts || fail "app-starts rc=$rc [$(head -c 300 "$b/stderr")]"
want=$(printf 'linuxbee: removed 1 half-made file linuxBee had left beside the library:\n  %s\nlinuxbee: removed 2 half-made files linuxBee had left among the playlists:\n  %s\n  %s' \
    "$b/data/linuxbee/.lbcopy-AbC123" "$b/data/linuxbee/playlists/.lbsave-ab12cd" "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz")
said=$(awk '/^linuxbee: removed/ { on = 1; print; next } on && /^  / { print; next } { on = 0 }' "$b/stderr")
[ "$said" = "$want" ] && pass app-said || fail "app-said [$(cat "$b/stderr")] want [$want]"
[ ! -e "$b/data/linuxbee/.lbcopy-AbC123" ] && [ ! -e "$b/data/linuxbee/playlists/.lbsave-ab12cd" ] \
    && [ ! -e "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz" ] && [ -e "$b/data/linuxbee/playlists/.lbsave-AB12CD" ] \
    && pass app-gone || fail "app-gone [$(ls -A "$b/data/linuxbee" "$b/data/linuxbee/playlists" | tr '\n' ' ')]"

echo "cli_open_leftovers: $fails failed"
[ "$fails" = 0 ]
