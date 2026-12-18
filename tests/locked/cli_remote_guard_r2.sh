#!/bin/sh
# LOCKED ACCEPTANCE TEST (N-3 round 2, RM-GUARD on the command line). Written by the planner, not the builder.
# Any text whose scheme is navidrome (any case, however percent-encoded, well-formed or not) is refused, as a
# whole argument and as an option's value given in the same argument (--to=VALUE). The command exits 3 and
# touches nothing. The current folder holds a real file at every place such a text names once "cleaned";
# it must be byte for byte as it was afterwards. A text that only carries such a value (--set=Title=...) is a
# value, not a path, and is still taken.
# Usage: cli_remote_guard_r2.sh /path/to/linuxbeectl
# Rules: docs/spec/remote.md, RM-GUARD round 2. The review: logs/review-fix-n3-review.md (§3, §4).
set -u
bin=$1
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-rguard2.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$work/data" "$work/config" "$work/cache" "$work/cwd" "$work/w"
fixture="$LINUXBEE_TEST_DATA/tags/basic.flac"
cd "$work/cwd" || exit 2
# The planted files, at every place a spelling below names once cleaned.
for f in navidrome:/k1/song/x navidrome:/k1/song/real.flac navidrome:/k1/song/sub/src.flac navidrome:/k1/song/sub/src.mp3 \
    NAVIDROME:/k1/song/x Navidrome:/k1/song/x navidrome:k1/song/x navidrome%3A/k1/song/x; do
    mkdir -p "$(dirname "$f")" && cp "$fixture" "$f" || { echo "FAIL cannot plant $f"; exit 1; }
done
cp "$fixture" "$work/w/src.flac"
cp "$fixture" "$work/w/t.flac"
snap() { (cd "$1" && find . -print0 | sort -z | xargs -0 -I{} sh -c 'if [ -d "{}" ]; then echo "D {}"; else echo "$(sha256sum < "{}" | cut -c1-64) {}"; fi'); }
before=$(snap "$work/cwd")
wbefore=$(snap "$work/w")
suffix='linuxbeectl works on files on this computer.'
# One row: the words name the remote text, the exit is 3, nothing under cwd or w changed.
row() { # $1: the label; the rest: the arguments
    label=$1
    shift
    "$bin" "$@" > "$work/stdout" 2> "$work/err" < /dev/null
    rc=$?
    said=$(head -n 1 "$work/err")
    case "$said" in
    *"$suffix") ok=1 ;;
    *) ok=0 ;;
    esac
    if [ "$rc" = 3 ] && [ "$ok" = 1 ] && [ "$(snap "$work/cwd")" = "$before" ] && [ "$(snap "$work/w")" = "$wbefore" ]; then
        pass "$label"
    else
        fail "$label: rc=$rc, said: $said"
        before=$(snap "$work/cwd")
        wbefore=$(snap "$work/w")
    fi
}
# Every option that takes a path, its value in the same argument, for every kind of spelling.
for u in navidrome://k1/song/sub navidrome://k1/song NAVIDROME://k1/song/sub navidrome:/k1/song/sub navidrome%3A//k1/song/sub; do
    row "organise --to=$u --replace" organise --to="$u" --keep-names --replace "$work/w/src.flac"
    row "organise --to=$u --delete-replaced" organise --to="$u" --keep-names --replace --delete-replaced "$work/w/src.flac"
    row "convert --output=$u/src.mp3" convert --no-tags --output="$u/src.mp3" --if-exists=overwrite "$work/w/src.flac"
    row "convert --out-dir=$u" convert --no-tags --out-dir="$u" --if-exists=overwrite "$work/w/src.flac"
    row "convert --ffmpeg=$u/x" convert --ffmpeg="$u/x" --output="$work/w/o.mp3" "$work/w/src.flac"
    row "library --db=$u/lib.db count" library --db="$u/lib.db" count
    row "library --db=$u/new.db scan" library --db="$u/new.db" scan "$work/w"
    row "tags write --picture=$u/x" tags write --picture="$u/x" "$work/w/src.flac"
done
# Every spelling as a whole argument, to the commands that move, trash, convert or tag.
for s in navidrome://k1/song navidrome://k1/song/ NAVIDROME://k1/song/x Navidrome://k1/song/x navidrome:/k1/song/x \
    navidrome:k1/song/x navidrome:///k1/song/x navidrome://k1//song/x navidrome://k1/../k1/song/x \
    navidrome%3A//k1/song/x NaviDrome%3a//k1/song/x navidrome%253A//k1/song/x; do
    row "trash $s" trash "$s"
    row "organise $s" organise --to "$work/out" --keep-names "$s"
    row "convert $s" convert --no-tags --out-dir "$work/out" "$s"
    row "tags write $s" tags write "$s" --set Title=x
    row "organise --to $s" organise --to "$s" --keep-names --replace "$work/w/src.flac"
done
# A value that only carries the scheme is a value: the tag is written, and the exit is 0.
"$bin" tags write --set=Title=navidrome://k1/song/x "$work/w/t.flac" > "$work/stdout" 2> "$work/err" < /dev/null
rc=$?
"$bin" tags read "$work/w/t.flac" 2> /dev/null | grep -q 'navidrome://k1/song/x' && written=1 || written=0
[ "$rc" = 0 ] && [ "$written" = 1 ] && pass "a tag value is not a path" || fail "a tag value is not a path: rc=$rc, $(head -n 1 "$work/err")"
[ ! -e "$work/out" ] && pass "no output folder was made" || fail "an output folder was made"
echo "cli_remote_guard_r2: $fails failed"
[ "$fails" = 0 ]
