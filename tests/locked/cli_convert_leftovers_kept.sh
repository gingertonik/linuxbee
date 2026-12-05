#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the planner, not the builder.
# Usage: cli_convert_leftovers_kept.sh /path/to/linuxbeectl     (LINUXBEE_TEST_DATA must be set)
# docs/spec/convert.md, C-CLEAN (CONV-SWEEP): before ffmpeg starts, a conversion removes what an
# earlier conversion of the same destination left (`.lbpart-` + six of a-z0-9 + `-` + the name), and
# nothing that has another name too (a hard link), nothing that is not a regular file, and nothing
# else. The fault (the review of SAFE-COPY-2, item 4): the sweep took the name of a hard link, so the
# user's other file lost that name. On main its two names became one.
# Everything happens in a temporary folder, on copies, with folders of its own for the program.
set -u
bin="$1"
data="${LINUXBEE_TEST_DATA:?}/convert"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-convleft.XXXXXX") || exit 2
trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
export XDG_DATA_HOME="$work/xdg-data" XDG_CONFIG_HOME="$work/xdg-config" XDG_CACHE_HOME="$work/xdg-cache"
command -v ffmpeg >/dev/null 2>&1 || { echo "FAIL ffmpeg is required for this test"; exit 1; }
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
is() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: want [$2] got [$3]"; fi; }
sum() { sha256sum "$1" 2>/dev/null | cut -c1-64; }
links() { stat -c %h "$1" 2>/dev/null; }

mkdir -p "$work/in" "$work/out" "$work/user"
cp "$data/tone.flac" "$work/in/a.flac"; chmod u+w "$work/in/a.flac"
printf "a file of the user's with two names\n" > "$work/user/keep-me.txt"
printf "a file of the user's a link leads to\n" > "$work/user/link-target.txt"
cp "$data/tone.mp3" "$work/out/.lbpart-real01-a.mp3"                  # a real leftover: goes
ln "$work/user/keep-me.txt" "$work/out/.lbpart-hlink1-a.mp3"          # a hard link: both names stay
ln -s "$work/user/link-target.txt" "$work/out/.lbpart-slink1-a.mp3"   # a link: stays
mkfifo "$work/out/.lbpart-fifo01-a.mp3"                               # not a regular file: stays
printf "the user's own\n" > "$work/out/a.part.mp3"                    # not the shape: stays
cp "$data/tone.mp3" "$work/out/.lbpart-real01-b.mp3"                  # another file's leftover: stays
K=$(sum "$work/user/keep-me.txt"); L=$(sum "$work/user/link-target.txt")

out=$("$bin" convert --format mp3 --out-dir "$work/out" "$work/in/a.flac" 2> "$work/err"); rc=$?
is "converted" "converted: $work/in/a.flac -> $work/out/a.mp3" "$out"
is "rc" "0" "$rc"
is "real-leftover-gone" "no" "$([ -e "$work/out/.lbpart-real01-a.mp3" ] && echo yes || echo no)"
is "hard-link-name-stays" "yes" "$([ -f "$work/out/.lbpart-hlink1-a.mp3" ] && echo yes || echo no)"
is "hard-link-two-names" "2" "$(links "$work/user/keep-me.txt")"
is "hard-link-bytes" "$K" "$(sum "$work/user/keep-me.txt")"
is "link-stays" "yes" "$([ -L "$work/out/.lbpart-slink1-a.mp3" ] && echo yes || echo no)"
is "link-target-bytes" "$L" "$(sum "$work/user/link-target.txt")"
is "fifo-stays" "yes" "$([ -p "$work/out/.lbpart-fifo01-a.mp3" ] && echo yes || echo no)"
is "other-shape-stays" "the user's own" "$(cat "$work/out/a.part.mp3")"
is "other-file-leftover-stays" "yes" "$([ -f "$work/out/.lbpart-real01-b.mp3" ] && echo yes || echo no)"
is "no-part-file-left" "" "$(cd "$work/out" && ls -A | grep '^\.lbpart-' | grep -v -e '^\.lbpart-hlink1-a\.mp3$' -e '^\.lbpart-slink1-a\.mp3$' -e '^\.lbpart-fifo01-a\.mp3$' -e '^\.lbpart-real01-b\.mp3$')"

echo "cli_convert_leftovers_kept: $fails failed"
[ "$fails" = 0 ]
