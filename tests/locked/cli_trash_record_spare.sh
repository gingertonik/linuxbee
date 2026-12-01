#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# O-RECORD (H2b's review, note 1, reachable from the command line: orchestrator 12-01 00:09): an
# organise into a folder below one named like a waiting folder keeps that folder in the trash
# record. FD-TIDY-SPARE: the trash command removes a half-made record linuxBee left in the home
# trash's `info`, and says it (fix-h2a2b).
# Usage: cli_trash_record_spare.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
set -u
bin=$1
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-recspare.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
T="$XDG_DATA_HOME/Trash"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/in" "$work/out/.linuxbee-replaced-1/al"

# Note 1: the target folder sits below a folder named .linuxbee-replaced-1.
cp "$data/tags/basic.mp3" "$work/in/s7.mp3"
printf 'the old one' > "$work/out/.linuxbee-replaced-1/al/s7.mp3"
"$bin" organise --replace --keep-names --to "$work/out/.linuxbee-replaced-1/al" "$work/in/s7.mp3" > "$work/said" 2>&1; rc=$?
[ "$rc" = 0 ] && pass nested-rc || fail "nested-rc rc=$rc [$(cat "$work/said")]"
[ "$(cat "$T/files/s7.mp3" 2> /dev/null)" = "the old one" ] && pass nested-in-trash || fail nested-in-trash
got=$(grep '^Path=' "$T/info/s7.mp3.trashinfo" 2> /dev/null)
[ "$got" = "Path=$work/out/.linuxbee-replaced-1/al/s7.mp3" ] && pass nested-path || fail "nested-path [$got]"
grep -q 'does not name the target folder' "$work/said" && fail "nested-said [$(cat "$work/said")]" || pass nested-said
[ "$(ls -A "$T/info")" = "s7.mp3.trashinfo" ] && pass nested-nothing-else || fail "nested-nothing-else [$(ls -A "$T/info" | tr '\n' ' ')]"

# FD-TIDY-SPARE: two half-made records in the home trash; one file sent.
printf 'half' > "$T/info/.lbrec-AbCdEf"
printf 'half' > "$T/info/.lbrec-x1Y2z3"
printf 'keep' > "$T/info/.lbrec-short"
printf 'a file' > "$work/in/sent.mp3"
out=$("$bin" trash "$work/in/sent.mp3" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass spare-rc || fail "spare-rc rc=$rc [$(cat "$work/err")]"
want=$(printf 'trashed: %s -> %s\nremoved 2 half-made trash records linuxBee had left:\n  %s\n  %s' \
    "$work/in/sent.mp3" "$T/files/sent.mp3" "$T/info/.lbrec-AbCdEf" "$T/info/.lbrec-x1Y2z3")
[ "$out" = "$want" ] && pass spare-said || fail "spare-said [$out] want [$want]"
[ ! -e "$T/info/.lbrec-AbCdEf" ] && [ ! -e "$T/info/.lbrec-x1Y2z3" ] && [ -e "$T/info/.lbrec-short" ] \
    && pass spare-gone || fail spare-gone

# One.
printf 'half' > "$T/info/.lbrec-Q9q9Q9"
printf 'a file' > "$work/in/two.mp3"
out=$("$bin" trash "$work/in/two.mp3" 2> /dev/null)
want=$(printf 'trashed: %s -> %s\nremoved 1 half-made trash record linuxBee had left:\n  %s' \
    "$work/in/two.mp3" "$T/files/two.mp3" "$T/info/.lbrec-Q9q9Q9")
[ "$out" = "$want" ] && pass one-said || fail "one-said [$out] want [$want]"

echo "cli_trash_record_spare: $fails failed"
[ "$fails" = 0 ]
