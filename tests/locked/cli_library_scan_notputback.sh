#!/bin/sh
# LOCKED ACCEPTANCE TEST. Written by the reviewer, not the builder.
# L-CLI, L-SETASIDE (fix-u1; the review of H1, N1): a set-aside file that cannot be given its name
# back for another reason than a taken name is listed with the reason; a name that is not UTF-8 is
# put back by its bytes. A folder of mode 0555 refuses the move; a user who can write it anyway
# (root) gets a SKIPPED line for that part.
# Usage: cli_library_scan_notputback.sh /path/to/linuxbeectl
set -u
bin=$1
fails=0
work=$(mktemp -d "${TMPDIR:-/tmp}/lb-notputback.XXXXXX") || exit 2
trap 'chmod -R u+rwx "$work" 2>/dev/null; rm -rf "$work"' EXIT
work=$(cd "$work" && pwd -P)
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
export QT_QPA_PLATFORM=offscreen LINUXBEE_LEFTOVER_AGE=0
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$work/m/.linuxbee-replaced-1" "$work/n/.linuxbee-replaced-1"
now=2026-11-13T12:00:00Z

# A folder that cannot be written: the file stays, and the reason is said.
printf 'the old a' > "$work/m/.linuxbee-replaced-1/a.mp3"
chmod 555 "$work/m"
if [ -w "$work/m" ]; then
    echo "SKIPPED: this user writes folders of mode 0555 (root?); the reason was not checked"
else
    out=$("$bin" library --db "$work/l1.db" scan --now "$now" "$work/m" 2> "$work/err"); rc=$?
    [ "$rc" = 0 ] && pass rc || fail "rc=$rc [$(cat "$work/err")]"
    want="could not put back 1 file that Organise had set aside, so it is left where it is:
  $work/m/.linuxbee-replaced-1/a.mp3 (the folder could not be written)"
    printf '%s\n' "$out" | grep -qxF "could not put back 1 file that Organise had set aside, so it is left where it is:" \
        && printf '%s\n' "$out" | grep -qxF "  $work/m/.linuxbee-replaced-1/a.mp3 (the folder could not be written)" \
        && pass reason-said || fail "reason-said [$out] want [$want]"
    printf '%s\n' "$out" | grep -q '^kept ' && fail "said-as-kept [$out]" || pass not-kept
    [ "$(cat "$work/m/.linuxbee-replaced-1/a.mp3")" = "the old a" ] && pass stays || fail stays
fi
chmod 755 "$work/m"

# A name that is not UTF-8: put back by its bytes.
printf 'the old caf' > "$work/n/.linuxbee-replaced-1/$(printf 'caf\351.mp3')"
out=$("$bin" library --db "$work/l2.db" scan --now "$now" "$work/n" 2> "$work/err"); rc=$?
[ "$rc" = 0 ] && pass rc2 || fail "rc2=$rc [$(cat "$work/err")]"
[ "$(cat "$work/n/$(printf 'caf\351.mp3')" 2>/dev/null)" = "the old caf" ] && pass bytes-back || fail "bytes-back [$(ls -A "$work/n" | od -c | head -3)]"
[ ! -e "$work/n/.linuxbee-replaced-1" ] && pass folder-gone || fail folder-gone
printf '%s\n' "$out" | grep -qxF "put back 1 file that Organise had set aside:" && pass said-put-back || fail "said-put-back [$out]"

echo "cli_library_scan_notputback: $fails failed"
[ "$fails" = 0 ]
