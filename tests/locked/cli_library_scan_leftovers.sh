#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# A scan removes the half-made files linuxBee left and says so (L-CLI, L-LEFTOVERS, fix-h2a1).
# Reading commands never do it. A scan whose storing is refused still says what it put back and
# removed, since the files have moved already (L-SETASIDE; N4 of H1's review).
# Usage: cli_library_scan_leftovers.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
# Everything happens in folders of this test's own. LINUXBEE_LEFTOVER_AGE=0 makes a file made
# here count as old. Needs sqlite3, to plant the refusal from outside the program.
set -u
bin=$1
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-leftovers.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
command -v sqlite3 > /dev/null || { echo "FAIL this test needs the sqlite3 program"; exit 1; }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/m/sub"
cp "$data/tags/basic.flac" "$work/m/a.flac"
printf 'half' > "$work/m/.lbpart-abc123-x.mp3"
printf 'half' > "$work/m/sub/.lbmove-q1w2e3"
printf 'the owner' > "$work/m/sub/.lbmove-q1w2e"
now=2026-11-13T12:00:00Z
lib="$work/library.db"

# Reading commands never remove anything.
"$bin" library --db "$lib" count > /dev/null 2>&1
"$bin" library --db "$lib" list > /dev/null 2>&1
[ -e "$work/m/.lbpart-abc123-x.mp3" ] && [ -e "$work/m/sub/.lbmove-q1w2e3" ] \
    && pass reading-leaves-them || fail reading-leaves-them

out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass removed-rc || fail "removed-rc rc=$rc [$(cat "$work/err")]"
first=$(printf '%s\n' "$out" | sed -n 1p)
[ "$first" = "added 1, updated 0, unchanged 0, missing 0, found again 0, not music 0" ] \
    && pass removed-result-line || fail "removed-result-line [$first]"
want=$(printf 'removed 2 half-made files linuxBee had left:\n  %s\n  %s' \
    "$work/m/.lbpart-abc123-x.mp3" "$work/m/sub/.lbmove-q1w2e3")
said=$(printf '%s\n' "$out" | sed -n '2,$p')
[ "$said" = "$want" ] && pass removed-said || fail "removed-said [$said] want [$want]"
[ ! -e "$work/m/.lbpart-abc123-x.mp3" ] && [ ! -e "$work/m/sub/.lbmove-q1w2e3" ] \
    && pass removed-gone || fail removed-gone
[ "$(cat "$work/m/sub/.lbmove-q1w2e")" = "the owner" ] && pass not-our-shape-kept || fail not-our-shape-kept

# One: the singular line.
printf 'half' > "$work/m/sub/.lbsave-k3x9qa-a.flac"
out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> /dev/null)
want=$(printf 'removed 1 half-made file linuxBee had left:\n  %s' "$work/m/sub/.lbsave-k3x9qa-a.flac")
said=$(printf '%s\n' "$out" | sed -n '2,$p')
[ "$said" = "$want" ] && pass one-said || fail "one-said [$said]"

# None: nothing more is said.
out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> /dev/null)
[ "$(printf '%s\n' "$out" | wc -l)" = 1 ] && pass none-said-nothing || fail "none-said-nothing [$out]"

# A storing the database refuses: no result line, the reason on standard error, exit 3, as
# before; but what the scan put back and removed is said on standard output first.
mkdir -p "$work/r/.linuxbee-replaced-1"
cp "$data/tags/basic.mp3" "$work/r/.linuxbee-replaced-1/old.mp3"
printf 'half' > "$work/r/.lbpart-abc123-y.mp3"
sqlite3 "$lib" "CREATE TRIGGER refuse_one BEFORE INSERT ON tracks BEGIN SELECT RAISE(ROLLBACK, 'refused for the test'); END" \
    || fail "the trigger could not be planted"
out=$("$bin" library --db "$lib" scan --now "$now" "$work/r" 2> "$work/err"); rc=$?
[ "$rc" = 3 ] && pass refused-rc || fail "refused-rc rc=$rc"
grep -q 'not stored' "$work/err" && pass refused-says-so || fail "refused-says-so [$(cat "$work/err")]"
want=$(printf 'put back 1 file that Organise had set aside:\n  %s\nremoved 1 half-made file linuxBee had left:\n  %s' \
    "$work/r/old.mp3" "$work/r/.lbpart-abc123-y.mp3")
[ "$out" = "$want" ] && pass refused-says-what-moved || fail "refused-says-what-moved [$out] want [$want]"
cmp -s "$data/tags/basic.mp3" "$work/r/old.mp3" && pass refused-put-back-whole || fail refused-put-back-whole

echo "cli_library_scan_leftovers: $fails failed"
[ "$fails" = 0 ]
