#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# Usage: cli_tagtool_secondnames.sh /path/to/linuxbeectl     (LINUXBEE_TEST_DATA must be set)
# Expected values: docs/spec/tagging-tools.md, G-REMOVE, and docs/spec/tag-writing.md, W-INVALID:
# a plain change may not take out the second name of a field or a key outside printable ASCII, so
# `tagtool remove --all` is refused (rc 3) on every file that holds one, and the file is left as it
# was (fix-81 is held until Undo gives back every value such a removal takes: correction of
# 2026-12-01).
# Works on copies in a folder of its own, with XDG folders of its own.
set -u
bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
data="${LINUXBEE_TEST_DATA:?}/tags"
fails=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export XDG_DATA_HOME="$work/xdg/data" XDG_CONFIG_HOME="$work/xdg/config" XDG_CACHE_HOME="$work/xdg/cache"
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
is() {
    label=$1; want=$2; got=$3
    if [ "$got" = "$want" ]; then pass "$label"; else fail "$label: got [$got] want [$want]"; fi
}
# The lines of `tags read` that are tags: fields and other keys.
said() { timeout 8 "$bin" tags read "$1" 2>/dev/null | grep -E '^(field|other) ' ; }

for f in twohomes.mp3 twohomes.flac twohomes.m4a twohomes-org.flac; do
    cp "$data/$f" "$work/$f"
    chmod u+w "$work/$f"
    before=$(sha256sum < "$work/$f")
    timeout 8 "$bin" tagtool remove --all "$work/$f" > "$work/out" 2>&1; rc=$?
    is "remove-all-$f-rc" 3 "$rc"
    is "remove-all-$f-untouched" "$before" "$(sha256sum < "$work/$f")"
done

# A second name named alone is refused too; the file is left as it was. (`--field PUBLISHER` would
# name the field Publisher, matched ignoring case: G-REMOVE. TOTALTRACKS is no field's name.)
cp "$data/twohomes.flac" "$work/again.flac"
chmod u+w "$work/again.flac"
is fixture-second-name "other TOTALTRACKS=13" "$(said "$work/again.flac" | grep '^other TOTALTRACKS=')"
before=$(sha256sum < "$work/again.flac")
timeout 8 "$bin" tagtool remove --field TOTALTRACKS "$work/again.flac" > "$work/out" 2>&1; rc=$?
is remove-second-name-rc 3 "$rc"
is remove-second-name-untouched "$before" "$(sha256sum < "$work/again.flac")"
is remove-second-name-stays "other TOTALTRACKS=13" "$(said "$work/again.flac" | grep '^other TOTALTRACKS=')"

[ "$fails" -eq 0 ] && echo "cli_tagtool_secondnames: 0 failed" && exit 0
echo "cli_tagtool_secondnames: $fails failed"
exit 1
