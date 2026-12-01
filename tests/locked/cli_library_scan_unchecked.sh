#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# A file the scan could not check (it cannot be opened, or the disk gives no locks) is left where it
# is and said, every scan (L-CLI, L-SETASIDE, L-LEFTOVERS, fix-h2a2a). Files that cannot be opened
# are made with mode 000; a user who can read them anyway (root) gets a SKIPPED line.
# Usage: cli_library_scan_unchecked.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
set -u
bin=$1
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-unchecked.XXXXXX") || exit 2
trap 'chmod -R u+rw "$work" 2>/dev/null; rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/m/.linuxbee-replaced-1"
cp "$data/tags/basic.flac" "$work/m/a.flac"
printf 'the old one' > "$work/m/.linuxbee-replaced-1/old.mp3"
printf 'half' > "$work/m/.lbpart-abc123-x.mp3"
chmod 000 "$work/m/.linuxbee-replaced-1/old.mp3" "$work/m/.lbpart-abc123-x.mp3"
if [ -r "$work/m/.lbpart-abc123-x.mp3" ]; then
    echo "SKIPPED: this user reads files of mode 000 (root?); NOTHING of this test was checked"
    echo "cli_library_scan_unchecked: 0 failed"
    exit 0
fi
now=2026-11-13T12:00:00Z
lib="$work/library.db"

out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass unchecked-rc || fail "unchecked-rc rc=$rc [$(cat "$work/err")]"
want=$(printf 'could not check 1 file that Organise had set aside, so it is left where it is:\n  %s (beside %s)\ncould not check 1 half-made file linuxBee had left, so it is left where it is:\n  %s' \
    "$work/m/.linuxbee-replaced-1/old.mp3" "$work/m/old.mp3" "$work/m/.lbpart-abc123-x.mp3")
said=$(printf '%s\n' "$out" | sed -n '2,$p')
[ "$said" = "$want" ] && pass unchecked-said || fail "unchecked-said [$said] want [$want]"
[ -e "$work/m/.linuxbee-replaced-1/old.mp3" ] && [ ! -e "$work/m/old.mp3" ] && [ -e "$work/m/.lbpart-abc123-x.mp3" ] \
    && pass unchecked-left || fail unchecked-left

# Said again by the next scan, and in the plural for two.
printf 'half' > "$work/m/.lbmove-abc123"
chmod 000 "$work/m/.lbmove-abc123"
out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> /dev/null)
want=$(printf 'could not check 1 file that Organise had set aside, so it is left where it is:\n  %s (beside %s)\ncould not check 2 half-made files linuxBee had left, so they are left where they are:\n  %s\n  %s' \
    "$work/m/.linuxbee-replaced-1/old.mp3" "$work/m/old.mp3" "$work/m/.lbmove-abc123" "$work/m/.lbpart-abc123-x.mp3")
said=$(printf '%s\n' "$out" | sed -n '2,$p')
[ "$said" = "$want" ] && pass again-said || fail "again-said [$said] want [$want]"

# Once it can be opened, it is put back and removed as usual.
chmod 644 "$work/m/.linuxbee-replaced-1/old.mp3" "$work/m/.lbpart-abc123-x.mp3" "$work/m/.lbmove-abc123"
"$bin" library --db "$lib" scan --now "$now" "$work/m" > /dev/null 2>&1
[ "$(cat "$work/m/old.mp3")" = "the old one" ] && [ ! -e "$work/m/.lbpart-abc123-x.mp3" ] \
    && pass opened-later || fail opened-later

echo "cli_library_scan_unchecked: $fails failed"
[ "$fails" = 0 ]
