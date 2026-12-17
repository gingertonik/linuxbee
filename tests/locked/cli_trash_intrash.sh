#!/bin/sh
# LOCKED ACCEPTANCE TEST (FD-INTRASH, the command line). Written by the planner, not the builder.
# Usage: cli_trash_intrash.sh /path/to/linuxbeectl
# The audit's repro (logs/security-audit-2026-12-16.md, F1), as a test: `linuxbeectl trash` on a file
# already in the trash. Expected values: docs/spec/delete-files.md, FD-INTRASH and FD-CLI. The trash is a
# folder of this test's own; the trashes at the top of a disk are tools/trash-intrash-disk.sh's.
set -u
bin="$1"
fails=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export XDG_DATA_HOME="$work/xdg-data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
T=$XDG_DATA_HOME/Trash
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
is() {
    label=$1; expected=$2; got=$3
    if [ "$got" = "$expected" ]; then pass "$label"; else fail "$label: got [$got] want [$expected]"; fi
}
# Every entry of the trash with its sha256, one per line, sorted.
listing() { (cd "$T" && find . -mindepth 1 \( -type f -exec sha256sum {} + \) -o \( ! -type f -print \)) | sort; }
where_are() { # the names in the trash holding these bytes
    (cd "$T" && find . -type f -exec sha256sum {} +) | grep "^$1 " | cut -c67- | tr '\n' ' '
}

mkdir -p "$work/m"
printf 'the only copy' > "$work/m/x.flac"
sum=$(sha256sum "$work/m/x.flac" | cut -d' ' -f1)
out=$("$bin" trash "$work/m/x.flac" 2> "$work/err"); rc=$?
is "the first time it goes" "0 trashed: $work/m/x.flac -> $T/files/x.flac" "$rc $out"
before=$(listing)

# The finding: the same file, from where it is now.
out=$("$bin" trash "$T/files/x.flac" 2> "$work/err"); rc=$?
is "in the trash: refused, exit 3" "3 refused: $T/files/x.flac: it is in the trash already" "$rc $out"
after=$(listing)
if [ "$after" = "$before" ]; then
    pass "the trash is as it was"
else
    fail "the trash changed; the bytes are now at: $(where_are "$sum")"
fi
grep -q "^Path=$work/m/x.flac\$" "$T/info/x.flac.trashinfo" 2> /dev/null && pass "the record still names where it came from" \
    || fail "the record is gone or changed"

# Other spellings: dots, and a linked folder.
ln -s "$T/files" "$work/into"
for p in "$T/files/../files/x.flac" "$T/files/./x.flac" "$work/into/x.flac"; do
    out=$("$bin" trash "$p" 2> "$work/err"); rc=$?
    case $out in
    "refused: "*": it is in the trash already") [ "$rc" = 3 ] && pass "refused as $p" || fail "rc $rc for $p" ;;
    *) fail "not refused as $p: $out" ;;
    esac
done
is "the trash is still as it was" "$before" "$(listing)"

# A record, and a file in a trashed folder.
mkdir -p "$T/files/Album"
printf 'deep' > "$T/files/Album/01.flac"
printf '[Trash Info]\nPath=/somewhere/Album\n' > "$T/info/Album.trashinfo"
before=$(listing)
out=$("$bin" trash "$T/info/x.flac.trashinfo" "$T/files/Album/01.flac" 2> "$work/err"); rc=$?
is "a record and a file in a trashed folder" \
    "3 refused: $T/info/x.flac.trashinfo: it is in the trash already
refused: $T/files/Album/01.flac: it is in the trash already" "$rc $out"
is "the trash is as it was, again" "$before" "$(listing)"

# Beside a file from outside, that one still goes, and the answer is 3.
printf 'other' > "$work/m/y.flac"
out=$("$bin" trash "$T/files/x.flac" "$work/m/y.flac" 2> "$work/err"); rc=$?
is "mixed" "3 refused: $T/files/x.flac: it is in the trash already
trashed: $work/m/y.flac -> $T/files/y.flac" "$rc $out"
is "x is still the only copy" "the only copy" "$(cat "$T/files/x.flac" 2> /dev/null)"

echo "cli_trash_intrash: $fails failed"
[ "$fails" = 0 ]
