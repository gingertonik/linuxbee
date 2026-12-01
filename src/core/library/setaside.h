#pragma once
#include <functional>

#include <QList>
#include <QString>
#include <QStringList>

// L-SETASIDE: what Organise set aside and a kill left behind. Private to the library and its tests.
namespace linuxbee::setaside {

// L-SETASIDE (fix-u2a): the three calls that give a waiting file its name back, so a test can
// answer for them. The real calls by default: renameat2 with RENAME_NOREPLACE, link and unlink.
struct MoveIo {
    std::function<int(const char *from, const char *to)> renameNoReplace;
    std::function<int(const char *from, const char *to)> link;
    std::function<int(const char *path)> unlink;
    MoveIo(); // the real calls
};
MoveIo &moveIo();

// fix-u1: a waiting file that could not be given its name back for another reason than a taken name
// (nor gone by then): where it waits, and the reason's words.
struct NotPutBackFile {
    QString waiting;
    QString why;
};

struct Swept {
    QStringList putBack; // the real paths of the files given back their names, ascending
    QStringList kept; // the waiting paths of the files that stay, ascending
    QStringList removed; // L-LEFTOVERS: the half-made files removed, ascending
    // fix-h2a2a: the waiting files and the old half-made files the sweep could not check (they
    // cannot be opened, or the disk gives no locks): left where they are, ascending.
    QStringList unchecked;
    QStringList leftoversUnchecked;
    QList<NotPutBackFile> notPutBack; // fix-u1: ascending by waiting path
};

// Looks below each of `folders` (clean paths), never through a link and never into a hidden
// folder, for folders named exactly `.linuxbee-replaced-N` (N from 1 to 9999, as Organise writes
// it). Each regular file directly in one, whose last change is older than the age
// (LINUXBEE_LEFTOVER_AGE in seconds, 600 when it is not named), is given back its name in the
// folder above by the never-replacing move of O-SPARE; when the name is taken it stays and is
// kept. A waiting file somebody holds (flock, not waiting) is left where it is, whatever its age,
// and not kept either: Organise has it at work (N2). A waiting folder left empty is taken away.
// A waiting file or a half-made file gets one of three answers (NM-SCRATCH-HOLD): held (the lock
// is refused as held): left, not said; could not check (it cannot be opened, or the lock fails
// for another reason): left, and in `unchecked` or `leftoversUnchecked`; free: as below.
// L-LEFTOVERS, in the same walk: every regular file of the exact shapes `.lbpart-` or `.lbsave-`
// + six of a-z and 0-9 + `-` + at least one byte, or `.lbmove-` + six and nothing after, whose
// last change (ctime) is older than the age (a younger one is passed over before anything is
// asked of it) and that nobody holds, is removed (while held). Nothing else is ever removed.
Swept sweepSetAside(const QStringList &folders);

// The path a file in a waiting folder had before it was set aside: the same name in the folder
// above the waiting folder.
QString realPathOf(const QString &waitingPath);

}
