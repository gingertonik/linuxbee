#!/bin/sh
# LOCKED ACCEPTANCE TEST (N-3, RM-GUARD, the command line). Written by the planner, not the builder.
# linuxbeectl works on files on this computer: every command given a remote track's path
# (navidrome://...) says so, exits 3, and touches nothing, whatever else it was given.
# Usage: cli_remote_guard.sh /path/to/linuxbeectl
# Rules: docs/spec/remote.md, RM-GUARD. Everything happens in folders of this test's own; the planted
# file is what the path would name once "cleaned" (navidrome:/k1/song/s1.flac, under the current folder).
set -u
bin=$1
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-rguard.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$work/data" "$work/config" "$work/cache" "$work/cwd/navidrome:/k1/song"
planted="$work/cwd/navidrome:/k1/song/s1.flac"
cp "$LINUXBEE_TEST_DATA/tags/basic.flac" "$planted" || { echo "FAIL no fixture"; exit 1; }
sum=$(sha256sum "$planted" | cut -d' ' -f1)
uri='navidrome://k1/song/s1.flac'
words='navidrome://k1/song/s1.flac is a track on Navidrome; linuxbeectl works on files on this computer.'
cd "$work/cwd" || exit 2
# Each command, with the path first and then last among other arguments, as a user might type it.
for cmd in tags tagtool gain organise trash convert cover playlist library; do
    for args in "$uri" "--x $uri" "$uri $work/cwd/other.flac"; do
        # shellcheck disable=SC2086
        "$bin" $cmd $args > "$work/out" 2> "$work/err" < /dev/null
        rc=$?
        if [ "$rc" = 3 ] && [ "$(head -n 1 "$work/err")" = "$words" ]; then
            pass "$cmd $args"
        else
            fail "$cmd $args: rc=$rc, said: $(head -n 1 "$work/err")"
        fi
    done
done
# Also a subcommand's own place: after the subcommand name.
for line in "tags write $uri --set Title=x" "tags read $uri" "tagtool remove --all $uri" "gain write $uri" \
    "playlist add Mix $uri" "trash send $uri" "organise --to $work/out --move $uri"; do
    # shellcheck disable=SC2086
    "$bin" $line > "$work/out" 2> "$work/err" < /dev/null
    rc=$?
    [ "$rc" = 3 ] && [ "$(head -n 1 "$work/err")" = "$words" ] && pass "$line" || fail "$line: rc=$rc, said: $(head -n 1 "$work/err")"
done
[ "$(sha256sum "$planted" | cut -d' ' -f1)" = "$sum" ] && pass "the planted file is untouched" || fail "the planted file changed"
[ ! -e "$work/out.mp3" ] && [ ! -d "$work/out" ] && pass "nothing was made" || fail "something was made"
made=$(find "$work/data" "$work/config" -mindepth 1 | head -3)
[ -z "$made" ] && pass "no profile was made" || fail "a profile was made: $made"
echo "cli_remote_guard: $fails failed"
[ "$fails" = 0 ]
