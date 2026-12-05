#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the planner, not the builder.
# Usage: cli_leftovers_owner.sh /path/to/linuxbeectl     (LINUXBEE_TEST_DATA must be set)
# The owner check of both leftover sweeps: a file of the leftover shape that belongs to another user
# is not taken, by a save (tag-safe-save.md, WS-KILLED, SAFE-COPY-2) nor by a conversion
# (convert.md, C-CLEAN, CONV-SWEEP). Our own leftover beside it goes, so the sweep is seen to run.
# Another user's file is made without root: `unshare` maps this user to 0 and the subordinate ids of
# /etc/subuid and /etc/subgid to 1 and up, and chowns the file to 1. Where that cannot be done (no
# subordinate ids, no newuidmap, no user namespaces), the test answers 77: skipped, and says why.
# Everything happens in a temporary folder, on copies, with folders of its own for the program.
set -u
bin="$1"
data="${LINUXBEE_TEST_DATA:?}"
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-owner.XXXXXX") || exit 2
trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
export XDG_DATA_HOME="$work/xdg-data" XDG_CONFIG_HOME="$work/xdg-config" XDG_CACHE_HOME="$work/xdg-cache"
command -v ffmpeg >/dev/null 2>&1 || { echo "FAIL ffmpeg is required for this test"; exit 1; }
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
is() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: want [$2] got [$3]"; fi; }
sum() { sha256sum "$1" 2>/dev/null | cut -c1-64; }

me=$(id -u); my=$(id -un)
sub=$(grep -E "^($my|$me):" /etc/subuid 2>/dev/null | head -1 | cut -d: -f2)
subg=$(grep -E "^($my|$me):" /etc/subgid 2>/dev/null | head -1 | cut -d: -f2)
# Makes the file another user's: uid and gid 1 inside the namespace are $sub and $subg outside.
# OWNER-HANG (CI run 47571132057): where user namespaces are refused, unshare fails and leaves its
# map helper alive with the test's output open, and ctest waits for that output to end. So it runs
# in a session of its own, with nothing of the test's open, for at most 10 s, and every process of
# that session is killed after it.
other() {
    rm -f "$work/pg"
    setsid -w sh -c 'echo $$ > "$1"; shift; exec "$@"' sh "$work/pg" \
        timeout -k 2 10 unshare --map-users="0:$me:1" --map-users="1:$sub:1" \
        --map-groups="0:$(id -g):1" --map-groups="1:$subg:1" --setuid 0 --setgid 0 \
        chown 1:1 "$1" </dev/null >/dev/null 2>&1
    made=$?
    [ -s "$work/pg" ] && kill -KILL -- "-$(cat "$work/pg")" 2>/dev/null
    return $made
}
mkdir -p "$work/probe"; : > "$work/probe/x"
if [ -z "$sub" ] || [ -z "$subg" ] || [ "$me" = 0 ] || ! other "$work/probe/x" \
    || [ "$(stat -c %u "$work/probe/x")" = "$me" ]; then
    echo "SKIP no subordinate ids to make another user's file here (/etc/subuid, newuidmap)"
    exit 77
fi
rm -f "$work/probe/x"

# A conversion: another user's `.lbpart-` leftover of the destination stays; ours goes.
mkdir -p "$work/in" "$work/out"
cp "$data/convert/tone.flac" "$work/in/a.flac"; chmod u+w "$work/in/a.flac"
cp "$data/convert/tone.mp3" "$work/out/.lbpart-other1-a.mp3"
cp "$data/convert/tone.mp3" "$work/out/.lbpart-ours01-a.mp3"
other "$work/out/.lbpart-other1-a.mp3"
O=$(sum "$work/out/.lbpart-other1-a.mp3")
out=$("$bin" convert --format mp3 --out-dir "$work/out" "$work/in/a.flac" 2> /dev/null); rc=$?
is "convert-rc" "0" "$rc"
is "convert-said" "converted: $work/in/a.flac -> $work/out/a.mp3" "$out"
is "convert-others-stays" "$O" "$(sum "$work/out/.lbpart-other1-a.mp3")"
is "convert-others-owner" "$sub" "$(stat -c %u "$work/out/.lbpart-other1-a.mp3" 2>/dev/null)"
is "convert-ours-gone" "no" "$([ -e "$work/out/.lbpart-ours01-a.mp3" ] && echo yes || echo no)"

# A save: another user's `.lbsave-` leftover of the file stays; ours goes.
mkdir -p "$work/s"
cp "$data/convert/tone.mp3" "$work/s/a.mp3"; chmod u+w "$work/s/a.mp3"
cp "$data/convert/tone.mp3" "$work/s/.lbsave-other1-a.mp3"
cp "$data/convert/tone.mp3" "$work/s/.lbsave-ours01-a.mp3"
other "$work/s/.lbsave-other1-a.mp3"
S=$(sum "$work/s/.lbsave-other1-a.mp3")
"$bin" tags write --set Title=Swept "$work/s/a.mp3" > /dev/null 2>&1; rc=$?
is "save-rc" "0" "$rc"
is "save-others-stays" "$S" "$(sum "$work/s/.lbsave-other1-a.mp3")"
is "save-others-owner" "$sub" "$(stat -c %u "$work/s/.lbsave-other1-a.mp3" 2>/dev/null)"
is "save-ours-gone" "no" "$([ -e "$work/s/.lbsave-ours01-a.mp3" ] && echo yes || echo no)"

echo "cli_leftovers_owner: $fails failed"
[ "$fails" = 0 ]
