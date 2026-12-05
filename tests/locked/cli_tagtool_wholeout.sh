#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the planner, not the builder.
# Usage: cli_tagtool_wholeout.sh /path/to/linuxbeectl     (LINUXBEE_TEST_DATA must be set)
# Expected values: docs/spec/tagging-tools.md (the command line, step 4: REASON is the first line a
# Failed save gave; the note, round 3) and docs/spec/tag-writing.md (W-WHOLE-OUT, round 2). REMOVE-WHOLE round 2: the
# review found `tagtool remove --all` Ok (rc 0) on a WAV whose INFO chunk runs past the end, every
# INFO field still shown; and every Failed removal printed only `could not save`.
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

# infocut.wav: fmt, data, an INFO chunk (Title, Artist) whose size runs 500 bytes past the end.
# twoape.mp3: the audio and two APEv2 tags; taking one out leaves the other.
for f in infocut.wav twoape.mp3; do
    cp "$data/$f" "$work/$f"
    chmod u+w "$work/$f"
    timeout 8 "$bin" tagtool remove --all "$work/$f" > "$work/out" 2> "$work/err"; rc=$?
    is "$f-rc" 3 "$rc"
    if grep -q "^failed: $work/$f: the APEv2 tag or INFO chunk could not be taken out: " "$work/err"; then
        pass "$f-says-why"
    else
        fail "$f-says-why: [$(head -n 2 "$work/err" | tr '\n' ' ')]"
    fi
    cmp -s "$data/$f" "$work/$f" && pass "$f-intact" || fail "$f-intact"
done

# hiddenape.mp3: an ID3v2 Title, the audio, an APEv2 tag (Title, Artist, Album) the file as read
# does not show. With --dry-run the note says what Remove all would delete unless the save is refused
# (LOCK-WHOLE); a real run says what it
# deleted, after the save (R-HIDDEN round 3; the owner's ruling, option 2).
cp "$data/hiddenape.mp3" "$work/hiddenape.mp3"
chmod u+w "$work/hiddenape.mp3"
timeout 8 "$bin" tagtool remove --all --dry-run "$work/hiddenape.mp3" > "$work/out" 2> "$work/err"; rc=$?
is hidden-dry-rc 0 "$rc"
grep -q "^note: $work/hiddenape.mp3: unless its save is refused, Remove all would delete its APEv2 tag, which linuxBee does not show (" "$work/err" \
    && pass hidden-dry-note || fail "hidden-dry-note: [$(head -n 2 "$work/err" | tr '\n' ' ')]"
cmp -s "$data/hiddenape.mp3" "$work/hiddenape.mp3" && pass hidden-dry-intact || fail hidden-dry-intact
timeout 8 "$bin" tagtool remove --all "$work/hiddenape.mp3" > "$work/out" 2> "$work/err"; rc=$?
is hidden-rc 0 "$rc"
grep -q "^note: $work/hiddenape.mp3: Remove all deleted its APEv2 tag, which linuxBee did not show (" "$work/err" \
    && pass hidden-note || fail "hidden-note: [$(head -n 2 "$work/err" | tr '\n' ' ')]"
is hidden-gone "" "$(timeout 8 "$bin" tags read "$work/hiddenape.mp3" 2>/dev/null | grep -E '^(field|other) ')"
# A file with nothing hidden gets no note.
cp "$data/twoape.mp3" "$work/plain.mp3"
chmod u+w "$work/plain.mp3"
timeout 8 "$bin" tagtool remove --all --dry-run "$work/plain.mp3" > "$work/out" 2> "$work/err"
grep -q '^note: ' "$work/err" && fail "plain-no-note: [$(head -n 1 "$work/err")]" || pass plain-no-note
# hiddentwoape.mp3: hidden values, but a second APEv2 tag: the save is refused, so nothing was
# deleted and no note says so (the review of round 2, item 4).
cp "$data/hiddentwoape.mp3" "$work/hiddentwoape.mp3"
chmod u+w "$work/hiddentwoape.mp3"
timeout 8 "$bin" tagtool remove --all "$work/hiddentwoape.mp3" > "$work/out" 2> "$work/err"; rc=$?
is refused-rc 3 "$rc"
grep -q "^failed: $work/hiddentwoape.mp3: " "$work/err" && pass refused-says-why || fail "refused-says-why: [$(head -n 2 "$work/err" | tr '\n' ' ')]"
grep -q '^note: ' "$work/err" && fail "refused-no-note: [$(grep '^note: ' "$work/err" | head -n 1)]" || pass refused-no-note
cmp -s "$data/hiddentwoape.mp3" "$work/hiddentwoape.mp3" && pass refused-intact || fail refused-intact
# apepic.mp3: an ID3v2 Title, the audio, an APEv2 tag with a Title and cover art. Remove all
# leaves the picture ("Embedded pictures stay"; W-WHOLE-OUT round 3).
cp "$data/apepic.mp3" "$work/apepic.mp3"
chmod u+w "$work/apepic.mp3"
timeout 8 "$bin" tagtool remove --all "$work/apepic.mp3" > "$work/out" 2> "$work/err"; rc=$?
is apepic-rc 0 "$rc"
is apepic-fields "" "$(timeout 8 "$bin" tags read "$work/apepic.mp3" 2>/dev/null | grep -E '^(field|other) ')"
is apepic-picture 1 "$(timeout 8 "$bin" tags read "$work/apepic.mp3" 2>/dev/null | grep -c '^picture ')"

[ "$fails" -eq 0 ] && { echo "all passed"; exit 0; }
echo "$fails failed"
exit 1
