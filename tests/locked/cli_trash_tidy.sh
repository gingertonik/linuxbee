#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# Moving files to the trash tidies the trash first, by the orchestrator's rules (FD-TIDY, fix-h2b):
# a record whose file is there is never removed; no file is ever removed; a record with no file
# goes only when it is more than 10 minutes old; a file with no record, or with an empty record, is
# named and not touched. Said once, after the outcomes.
# Usage: cli_trash_tidy.sh /path/to/linuxbeectl   (LINUXBEE_TEST_DATA set)
# The trash is this test's own, under its own XDG_DATA_HOME; the debris is made here by hand.
set -u
bin=$1
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-tidy.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen
unset LINUXBEE_LEFTOVER_AGE
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
T="$XDG_DATA_HOME/Trash"
mkdir -p "$T/files" "$T/info" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/m" "$work/elsewhere"
old=202001010000
record() { printf '[Trash Info]\nPath=%s\nDeletionDate=2020-01-01T00:00:00\n' "$2" > "$T/info/$1.trashinfo"; }
# A record and its file: never removed.
printf 'kept' > "$T/files/kept.mp3"; record kept.mp3 "$work/m/kept.mp3"; touch -t $old "$T/info/kept.mp3.trashinfo"
# An old record with no file: removed.
record gone.mp3 "$work/m/gone.mp3"; touch -t $old "$T/info/gone.mp3.trashinfo"
# A fresh record with no file (another program, mid-trash): left.
record fresh.mp3 "$work/m/fresh.mp3"
# A file with no record (the debris of a kill inside the mover): named, not touched.
printf 'debris' > "$T/files/wzYpcq"
# An empty record whose file is there: kept, and the file named.
printf 'empty' > "$T/files/empty.mp3"; : > "$T/info/empty.mp3.trashinfo"; touch -t $old "$T/info/empty.mp3.trashinfo"
# Not records: never removed, however old.
printf 'x' > "$T/info/notes.txt"; touch -t $old "$T/info/notes.txt"
printf 'x' > "$T/info/half.trashinfo.lbsave-Ab12Cd"; touch -t $old "$T/info/half.trashinfo.lbsave-Ab12Cd"
printf 'x' > "$T/info/.trashinfo"; touch -t $old "$T/info/.trashinfo"
record target.mp3 "$work/m/target.mp3"; touch -t $old "$T/info/target.mp3.trashinfo"
mv "$T/info/target.mp3.trashinfo" "$work/elsewhere/target.mp3.trashinfo"
ln -s "$work/elsewhere/target.mp3.trashinfo" "$T/info/link.mp3.trashinfo"
cp "$data/tags/basic.flac" "$work/m/one.flac"
cp "$data/tags/basic.mp3" "$work/m/two.mp3"

# A trash command that sends nothing tidies nothing.
out=$("$bin" trash "$work/m/nothing.flac" 2> /dev/null)
[ "$out" = "not there: $work/m/nothing.flac" ] && pass nothing-sent-said || fail "nothing-sent-said [$out]"
[ -e "$T/info/gone.mp3.trashinfo" ] && pass nothing-sent-tidies-nothing || fail nothing-sent-tidies-nothing

out=$("$bin" trash "$work/m/one.flac" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass tidy-rc || fail "tidy-rc rc=$rc [$(cat "$work/err")]"
want=$(printf 'trashed: %s -> %s\nremoved 1 trash record with no file\n1 file in the trash has no record:\n  %s\n1 file in the trash has an empty record:\n  %s' \
    "$work/m/one.flac" "$T/files/one.flac" "$T/files/wzYpcq" "$T/files/empty.mp3")
[ "$out" = "$want" ] && pass tidy-said || fail "tidy-said [$out] want [$want]"
[ ! -e "$T/info/gone.mp3.trashinfo" ] && pass old-record-without-file-gone || fail old-record-without-file-gone
[ -e "$T/info/fresh.mp3.trashinfo" ] && pass fresh-record-without-file-left || fail fresh-record-without-file-left
[ "$(cat "$T/files/kept.mp3")" = kept ] && [ -s "$T/info/kept.mp3.trashinfo" ] && pass record-with-file-kept || fail record-with-file-kept
[ "$(cat "$T/files/wzYpcq")" = debris ] && pass file-without-record-untouched || fail file-without-record-untouched
[ "$(cat "$T/files/empty.mp3")" = empty ] && [ -e "$T/info/empty.mp3.trashinfo" ] && pass empty-record-and-file-kept || fail empty-record-and-file-kept
[ -e "$T/info/notes.txt" ] && [ -e "$T/info/half.trashinfo.lbsave-Ab12Cd" ] && [ -e "$T/info/.trashinfo" ] \
    && pass not-records-left || fail not-records-left
[ -L "$T/info/link.mp3.trashinfo" ] && [ -e "$work/elsewhere/target.mp3.trashinfo" ] && pass link-left || fail link-left
[ -s "$T/info/one.flac.trashinfo" ] && cmp -s "$data/tags/basic.flac" "$T/files/one.flac" && pass sent-whole || fail sent-whole

# Said once: the record is gone, so the next send names only what is still there.
out=$("$bin" trash "$work/m/two.mp3" 2> /dev/null)
want=$(printf 'trashed: %s -> %s\n1 file in the trash has no record:\n  %s\n1 file in the trash has an empty record:\n  %s' \
    "$work/m/two.mp3" "$T/files/two.mp3" "$T/files/wzYpcq" "$T/files/empty.mp3")
[ "$out" = "$want" ] && pass again-said || fail "again-said [$out]"

echo "cli_trash_tidy: $fails failed"
[ "$fails" = 0 ]
