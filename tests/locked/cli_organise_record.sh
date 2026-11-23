#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# The trash record of a file Organise replaced names the place it came from, its other lines are as
# the trash wrote them, and nothing else is left in the trash's info folder (O-REPLACED, fix-h2b).
# A replaced file with a name too long for the trash is kept and the reason said (FD-NAMES).
# Usage: cli_organise_record.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
# The trash is this test's own, under its own XDG_DATA_HOME.
set -u
bin=$1
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-record.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
T="$XDG_DATA_HOME/Trash"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/in" "$work/out"
cp "$data/tags/basic.mp3" "$work/in/x.mp3"
printf 'the old one' > "$work/out/x.mp3"
"$bin" organise --replace --keep-names --to "$work/out" "$work/in/x.mp3" > "$work/said" 2>&1; rc=$?
[ "$rc" = 0 ] && pass organise-rc || fail "organise-rc rc=$rc [$(cat "$work/said")]"
[ "$(cat "$T/files/x.mp3" 2> /dev/null)" = "the old one" ] && pass old-in-trash || fail old-in-trash
rec="$T/info/x.mp3.trashinfo"
[ "$(sed -n 1p "$rec")" = "[Trash Info]" ] && pass record-head || fail "record-head [$(sed -n 1p "$rec")]"
[ "$(grep '^Path=' "$rec")" = "Path=$work/out/x.mp3" ] && pass record-path || fail "record-path [$(grep '^Path=' "$rec")]"
[ "$(grep -c '^DeletionDate=' "$rec")" = 1 ] && pass record-date || fail record-date
[ "$(wc -l < "$rec" | tr -d ' ')" = 3 ] && pass record-lines || fail "record-lines [$(cat "$rec")]"
[ "$(ls -A "$T/info")" = "x.mp3.trashinfo" ] && pass nothing-else-in-info || fail "nothing-else-in-info [$(ls -A "$T/info" | tr '\n' ' ')]"
[ "$(ls -A "$work/out")" = "x.mp3" ] && pass no-waiting-folder-left || fail "no-waiting-folder-left [$(ls -A "$work/out" | tr '\n' ' ')]"

# A replaced file whose name the trash cannot take (FD-NAMES: more than 245 bytes) is kept where it
# waits, and the reason is said; the trash is not tried (orchestrator's note 4 on C1's review).
long=$(printf 'n%.0s' $(seq 1 242)).mp3
ok=$(printf 'k%.0s' $(seq 1 241)).mp3
rm -rf "$work/in" "$work/out" "$T"; mkdir -p "$work/in" "$work/out"
cp "$data/tags/basic.mp3" "$work/in/$long"; printf 'the old long one' > "$work/out/$long"
cp "$data/tags/basic.mp3" "$work/in/$ok"; printf 'the old 245' > "$work/out/$ok"
"$bin" organise --replace --keep-names --to "$work/out" "$work/in/$long" > "$work/said" 2> "$work/warn"; rc=$?
[ "$rc" = 0 ] && pass long-rc || fail "long-rc rc=$rc [$(cat "$work/warn")]"
[ "$(cat "$work/warn")" = "warning: $work/in/$long: replaced; the old file is still at $work/out/.linuxbee-replaced-1/$long: the name is too long for the trash: 246 bytes, and the trash takes names of up to 245" ] \
    && pass long-said || fail "long-said [$(cat "$work/warn")]"
[ "$(cat "$work/out/.linuxbee-replaced-1/$long" 2> /dev/null)" = "the old long one" ] && pass long-kept || fail long-kept
[ "$(ls -A "$T/files" "$T/info" 2> /dev/null | grep -c .)" = 0 ] && pass long-trash-untried || fail "long-trash-untried [$(ls -A "$T/files" "$T/info" 2> /dev/null | tr '\n' ' ')]"
"$bin" organise --replace --keep-names --to "$work/out" "$work/in/$ok" > "$work/said" 2> "$work/warn"; rc=$?
[ "$rc" = 0 ] && [ ! -s "$work/warn" ] && pass at-245-no-warning || fail "at-245-no-warning rc=$rc [$(cat "$work/warn")]"
[ "$(cat "$T/files/$ok" 2> /dev/null)" = "the old 245" ] && pass at-245-in-trash || fail "at-245-in-trash [$(cat "$work/said")]"

echo "cli_organise_record: $fails failed"
[ "$fails" = 0 ]
