#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# L-OPEN-LEFTOVERS, Y-LEFTOVERS (fix-h2a2f): a half-made copy or spare the opening could not check
# is said on standard error with its path, by linuxbeectl and by the application; it stays. A file
# of mode 000 cannot be opened to be checked; a user who can read it anyway (root) gets a SKIPPED
# line.
# Usage: cli_open_unchecked.sh /path/to/linuxbeectl   (LINUXBEE_APP set)
set -u
bin=$1
app="${LINUXBEE_APP:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-openunchecked.XXXXXX") || exit 2
trap 'chmod -R u+rw "$work" 2>/dev/null; rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/lib" "$work/nothing"
now=2026-11-13T12:00:00Z
lib="$work/lib/library.db"
"$bin" library --db "$lib" scan --now "$now" "$work/nothing" > /dev/null 2>&1
printf 'half' > "$work/lib/.lbcopy-Zz9Zz9"
chmod 000 "$work/lib/.lbcopy-Zz9Zz9"
if [ -r "$work/lib/.lbcopy-Zz9Zz9" ]; then
    echo "SKIPPED: this user reads files of mode 000 (root?); NOTHING of this test was checked"
    echo "cli_open_unchecked: 0 failed"
    exit 0
fi
"$bin" library --db "$lib" scan --now "$now" "$work/nothing" > /dev/null 2> "$work/err"
want=$(printf 'linuxbeectl: could not check 1 half-made file linuxBee had left beside the library, so it is left where it is:\n  %s' "$work/lib/.lbcopy-Zz9Zz9")
[ "$(cat "$work/err")" = "$want" ] && pass ctl-said || fail "ctl-said [$(cat "$work/err")] want [$want]"
[ -e "$work/lib/.lbcopy-Zz9Zz9" ] && pass ctl-stays || fail ctl-stays

# The application: the library's folder and the playlists.
b="$work/box"
mkdir -p "$b/config" "$b/data/linuxbee/playlists/Rock" "$b/cache" "$b/tmp"
blib="$b/data/linuxbee/library.db"
"$bin" library --db "$blib" scan --now "$now" "$work/nothing" > /dev/null 2>&1
printf 'half' > "$b/data/linuxbee/.lbcopy-AbC123"
printf 'half' > "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz"
printf 'half' > "$b/data/linuxbee/playlists/.lbsave-ab12cd"
chmod 000 "$b/data/linuxbee/.lbcopy-AbC123" "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz"
XDG_CONFIG_HOME="$b/config" XDG_DATA_HOME="$b/data" XDG_CACHE_HOME="$b/cache" TMPDIR="$b/tmp" timeout 30 "$app" --screenshot "$b/w.png" > /dev/null 2> "$b/stderr"; rc=$?
[ "$rc" = 0 ] && [ -s "$b/w.png" ] && pass app-starts || fail "app-starts rc=$rc [$(head -c 300 "$b/stderr")]"
want=$(printf 'linuxbee: removed 1 half-made file linuxBee had left among the playlists:\n  %s\nlinuxbee: could not check 1 half-made file linuxBee had left beside the library, so it is left where it is:\n  %s\nlinuxbee: could not check 1 half-made file linuxBee had left among the playlists, so it is left where it is:\n  %s' \
    "$b/data/linuxbee/playlists/.lbsave-ab12cd" "$b/data/linuxbee/.lbcopy-AbC123" "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz")
said=$(awk '/^linuxbee: (removed|could not check)/ { on = 1; print; next } on && /^  / { print; next } { on = 0 }' "$b/stderr")
[ "$said" = "$want" ] && pass app-said || fail "app-said [$(cat "$b/stderr")] want [$want]"
[ -e "$b/data/linuxbee/.lbcopy-AbC123" ] && [ -e "$b/data/linuxbee/playlists/Rock/.lbsave-zz99zz" ] \
    && [ ! -e "$b/data/linuxbee/playlists/.lbsave-ab12cd" ] && pass app-files || fail app-files

echo "cli_open_unchecked: $fails failed"
[ "$fails" = 0 ]
