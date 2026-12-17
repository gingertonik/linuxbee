#!/bin/sh
# LOCKED. Written by the planner, not the builder. Goes to tools/trash-intrash-disk.sh.
# Usage: trash-intrash-disk.sh BUILD-FOLDER | /path/to/linuxbeectl
#
# docs/spec/delete-files.md, FD-INTRASH, for the trashes no test in a temporary folder can reach: a disk's
# own (TOP/.Trash-UID and TOP/.Trash/UID), and the data folder's on a disk that is not btrfs. In a user
# name space of its own (`unshare -r -m`, no root) it mounts memory disks (tmpfs) and runs the real
# command. Nothing outside its own temporary folder is touched; the mounts end with the name space.
# The skeleton and every guard are tools/second-disk-trash.sh's, as reviewed for fix-92.
#
# Where a user name space is refused it prints "SKIPPED: ..." and answers 77: the rule is then not held
# there. 0 only when everything was tried. The last line is "trash-intrash-disk: N failed".
# On a failure it says where the file's bytes went (or that they are nowhere): on tmpfs that settles
# whether the finding destroys bytes on a disk that is not btrfs. ext4 and xfs are not settled here (a
# loop mount needs root): that is the review's hand check, in the package's TASK.md.
# The lines compared are standard output only: the tidy's notes (FD-TIDY) go to standard error.
set -u
case "${1:-}" in
'') echo "usage: trash-intrash-disk.sh BUILD-FOLDER | LINUXBEECTL" >&2; exit 2 ;;
/*) ctl=$1 ;;
*) ctl=$(pwd)/$1 ;;
esac
[ -d "$ctl" ] && ctl=$ctl/src/cli/linuxbeectl
[ -x "$ctl" ] || { echo "no linuxbeectl at $ctl" >&2; exit 2; }

skipped() {
    echo "SKIPPED: $1; FD-INTRASH on another disk is not held by this run"
    echo "trash-intrash-disk: 0 failed"
    exit 77
}
own_space() {
    read -r a b c < /proc/self/uid_map 2> /dev/null || return 1
    [ "$a $b $c" != "0 0 4294967295" ]
}

if [ "${LINUXBEE_TIT_INSIDE:-}" != 1 ]; then
    command -v unshare > /dev/null 2>&1 && unshare -r -m true 2> /dev/null || skipped "no user name spaces here"
    work=$(mktemp -d "${TMPDIR:-/tmp}/lb-tit.XXXXXX") || exit 2
    trap 'rm -rf "$work"' EXIT
    trap 'exit 143' TERM INT HUP
    case $work in
    *[!A-Za-z0-9._/-]*) skipped "the temporary folder's path has a character this script does not work with" ;;
    esac
    for attempt in 1 2; do
        LINUXBEE_TIT_INSIDE=1 LINUXBEE_TIT_WORK=$work unshare -r -m sh "$0" "$ctl"
        rc=$?
        [ -e "$work/began" ] && exit $rc
    done
    skipped "the name space could not be made (tried twice)"
fi

# ---- inside the name space, where this user is user 0 ----
S=$LINUXBEE_TIT_WORK
own_space || { echo "trash-intrash-disk: not in a name space of its own; nothing was done" >&2; exit 2; }
case $S in
'' | *[!A-Za-z0-9._/-]*) echo "trash-intrash-disk: no work folder, or one this script does not work with" >&2; exit 2 ;;
esac
case ${S##*/} in
lb-tit.??????) ;;
*) echo "trash-intrash-disk: the work folder is not one this script made; nothing was done" >&2; exit 2 ;;
esac
[ -d "$S" ] && [ ! -L "$S" ] && [ -z "$(ls -A "$S")" ] || { echo "trash-intrash-disk: the work folder is not there, or not empty; nothing was done" >&2; exit 2; }
: > "$S/began"
uid=$(id -u)
fails=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
is() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: [$2], wanted [$3]"; fi; }
listing() { (cd "$1" && find . -mindepth 1 \( -type f -exec sha256sum {} + \) -o \( ! -type f -print \)) | sort; }
SENT='the file that is sent, then sent again'
SUM=$(printf '%s\n' "$SENT" | sha256sum | cut -d' ' -f1)

mkdir -p "$S/try"
mount -t tmpfs -o size=1m tmpfs "$S/try" 2> /dev/null || {
    echo "SKIPPED: a memory disk cannot be mounted in the name space; FD-INTRASH on another disk is not held by this run"
    echo "trash-intrash-disk: 0 failed"
    exit 77
}
umount "$S/try"

# fresh NAME KIND: a data folder and a disk of its own. KIND:
#   dash    the disk's TOP/.Trash-UID
#   shared  the disk's TOP/.Trash/UID (TOP/.Trash with the sticky bit)
#   home    the data folder's own trash, with the data folder on the memory disk
fresh() {
    W=$S/$1
    mkdir -p "$W/home" "$W/config" "$W/cache" "$W/tmp" "$W/disk"
    mount -t tmpfs -o size=8m tmpfs "$W/disk" || { fail "$1: no disk"; return 1; }
    mkdir -p "$W/disk/music"
    case $2 in
    dash) D=$W/data; T=$W/disk/.Trash-$uid ;;
    shared) D=$W/data; mkdir "$W/disk/.Trash"; chmod 1777 "$W/disk/.Trash"; T=$W/disk/.Trash/$uid ;;
    home) D=$W/disk/data; T=$D/Trash ;;
    esac
    mkdir -p "$D" "$T/files" "$T/info"
    chmod 700 "$T"
    export HOME="$W/home" XDG_DATA_HOME="$D" XDG_CONFIG_HOME="$W/config" XDG_CACHE_HOME="$W/cache" TMPDIR="$W/tmp"
    SRC=$W/disk/music/a.mp3
    printf '%s\n' "$SENT" > "$SRC"
}
for kind in dash shared home; do
    fresh "$kind" $kind || continue
    out=$("$ctl" trash "$SRC" 2> /dev/null); rc=$?
    # The control: it went to the trash this case is about. Without that, the rest shows nothing.
    is "$kind: the control went to $T" "$rc $out" "0 trashed: $SRC -> $T/files/a.mp3"
    before=$(listing "$T")
    out=$("$ctl" trash "$T/files/a.mp3" 2> /dev/null); rc=$?
    is "$kind: sent again, refused" "$rc $out" "3 refused: $T/files/a.mp3: it is in the trash already"
    after=$(listing "$T")
    if [ "$after" = "$before" ]; then
        pass "$kind: the trash is as it was"
    else
        held=$( (cd "$W/disk" && find . -type f -exec sha256sum {} +) | grep "^$SUM " | cut -c67- | tr '\n' ' ')
        fail "$kind: the trash changed; the bytes are ${held:+at: }${held:-nowhere on the disk}"
    fi
    mkdir -p "$T/files/Album"
    printf 'deep\n' > "$T/files/Album/01.mp3"
    printf '[Trash Info]\nPath=/somewhere/Album\n' > "$T/info/Album.trashinfo"
    before=$(listing "$T")
    out=$("$ctl" trash "$T/files/Album/01.mp3" "$T/info/a.mp3.trashinfo" 2> /dev/null); rc=$?
    is "$kind: a file in a trashed folder and a record, refused" "$rc $out" "3 refused: $T/files/Album/01.mp3: it is in the trash already
refused: $T/info/a.mp3.trashinfo: it is in the trash already"
    is "$kind: the trash is as it was, again" "$(listing "$T")" "$before"
    umount "$W/disk" 2> /dev/null
done
echo "trash-intrash-disk: $fails failed"
[ "$fails" = 0 ]
