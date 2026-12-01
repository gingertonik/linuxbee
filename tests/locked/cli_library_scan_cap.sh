#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# L-CLI (fix-h2a2d; the review of fix-h2a2a, item 3): each list a scan prints names at most 20
# paths and then `  and M more`; the heading keeps the whole count. Files a scan cannot check are
# made with mode 000; a user who can read them anyway (root) gets a SKIPPED line for that part.
# Usage: cli_library_scan_cap.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
set -u
bin=$1
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-cap.XXXXXX") || exit 2
trap 'chmod -R u+rw "$work" 2>/dev/null; rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/m"
now=2026-11-13T12:00:00Z
lib="$work/library.db"

# 22 half-made files removed: 20 named, then the rest counted.
i=0
while [ $i -lt 22 ]; do printf 'half' > "$work/m/.lbpart-a$(printf '%05d' $i)-x.mp3"; i=$((i + 1)); done
out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass removed-rc || fail "removed-rc rc=$rc [$(cat "$work/err")]"
want=$( { echo "removed 22 half-made files linuxBee had left:"; i=0; while [ $i -lt 20 ]; do echo "  $work/m/.lbpart-a$(printf '%05d' $i)-x.mp3"; i=$((i + 1)); done; echo "  and 2 more"; } )
said=$(printf '%s\n' "$out" | sed -n '2,$p')
[ "$said" = "$want" ] && pass removed-capped || fail "removed-capped [$said]"
[ "$(ls -A "$work/m" | grep -c '^\.lbpart-')" = 0 ] && pass removed-all || fail "removed-all [$(ls -A "$work/m" | wc -l) left]"

# 21 set-aside files it cannot check: 20 named, then 1 counted.
mkdir -p "$work/m/.linuxbee-replaced-1"
i=0
while [ $i -lt 21 ]; do
    f="$work/m/.linuxbee-replaced-1/s$(printf '%05d' $i).mp3"
    printf 'old' > "$f"; chmod 000 "$f"; i=$((i + 1))
done
if [ -r "$work/m/.linuxbee-replaced-1/s00000.mp3" ]; then
    echo "SKIPPED: this user reads files of mode 000 (root?); the could-not-check cap was not checked"
else
    out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> /dev/null)
    want=$( { echo "could not check 21 files that Organise had set aside, so they are left where they are:"; i=0; while [ $i -lt 20 ]; do n=$(printf '%05d' $i); echo "  $work/m/.linuxbee-replaced-1/s$n.mp3 (beside $work/m/s$n.mp3)"; i=$((i + 1)); done; echo "  and 1 more"; } )
    said=$(printf '%s\n' "$out" | sed -n '2,$p')
    [ "$said" = "$want" ] && pass unchecked-capped || fail "unchecked-capped [$said]"
fi

# Twenty exactly: no "and" line.
chmod -R u+rw "$work/m/.linuxbee-replaced-1"; rm -rf "$work/m/.linuxbee-replaced-1"
i=0
while [ $i -lt 20 ]; do printf 'half' > "$work/m/.lbpart-b$(printf '%05d' $i)-x.mp3"; i=$((i + 1)); done
out=$("$bin" library --db "$lib" scan --now "$now" "$work/m" 2> /dev/null)
[ "$(printf '%s\n' "$out" | grep -c '^  /')" = 20 ] && ! printf '%s\n' "$out" | grep -q '^  and ' \
    && pass twenty-whole || fail "twenty-whole [$out]"

echo "cli_library_scan_cap: $fails failed"
[ "$fails" = 0 ]
