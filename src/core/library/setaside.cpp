#include "library/setaside.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "remote/guard.h"

namespace linuxbee::setaside {
namespace {

// The age, in nanoseconds, that a file must be older than: LINUXBEE_LEFTOVER_AGE seconds, or 600.
qint64 leftoverAgeNs()
{
    bool ok = false;
    const qint64 seconds = qEnvironmentVariable("LINUXBEE_LEFTOVER_AGE").toLongLong(&ok);
    return (ok && seconds >= 0 ? seconds : 600) * 1000000000LL;
}

qint64 nowNs()
{
    timespec now { };
    ::clock_gettime(CLOCK_REALTIME, &now);
    return qint64(now.tv_sec) * 1000000000LL + now.tv_nsec;
}

bool olderThan(const struct stat &info, qint64 ageNs)
{
    const qint64 changed = qint64(info.st_ctim.tv_sec) * 1000000000LL + info.st_ctim.tv_nsec;
    return nowNs() - changed > ageNs;
}

// `.linuxbee-replaced-N`, N from 1 to 9999 with no leading zero, as execute.cpp writes it.
bool isWaitingName(const QByteArray &name)
{
    static const QByteArray prefix(".linuxbee-replaced-");
    if (!name.startsWith(prefix))
        return false;
    const QByteArray digits = name.mid(prefix.size());
    if (digits.isEmpty() || digits.size() > 4 || digits.at(0) == '0')
        return false;
    for (const char c : digits) {
        if (c < '0' || c > '9')
            return false;
    }
    return true;
}

// L-LEFTOVERS: `.lbpart-` or `.lbsave-`, six of a-z and 0-9, `-` and at least one byte more; or
// `.lbmove-`, six of them and nothing after.
bool isLeftoverName(const QByteArray &name)
{
    const auto sixAt = [&name](qsizetype at) {
        if (name.size() < at + 6)
            return false;
        for (qsizetype i = at; i < at + 6; ++i) {
            const char c = name.at(i);
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
                return false;
        }
        return true;
    };
    if (name.startsWith(".lbmove-"))
        return name.size() == 8 + 6 && sixAt(8);
    if (name.startsWith(".lbpart-") || name.startsWith(".lbsave-"))
        return name.size() >= 8 + 6 + 1 + 1 && sixAt(8) && name.at(14) == '-';
    return false;
}

// Why a put-back was refused when the reason is not an errno of the call (2g: this was a made-up
// errno, 1000000).
enum class Reason {
    Call, // the errno of the call that refused (`Refusal::error`)
    NoSecondNames, // fix-u2a: the disk refused a second name with EPERM: a disk without them
};

struct Refusal {
    int error
        = 0; // 0: put back (or counted as gone, see below); else the errno of the refusing call
    Reason reason = Reason::Call;
    bool atOwnNameToo
        = false; // 2g: the second name could not be taken back: the file has two names
};

Refusal refusedWith(int error, Reason reason = Reason::Call)
{
    Refusal refusal;
    refusal.error = error;
    refusal.reason = reason;
    return refusal;
}

// L-SETASIDE (fix-u1, fix-u2a, 2g): gives a waiting file its name back by the bytes of both names:
// the never-replacing rename, or where the disk does not know it (EINVAL) a second name (link,
// which never replaces) made first and then the first name taken away. Never a copy. `held` is the
// file being moved, held by the caller: a second name counts only while it names that file (device
// and number read from the hold). `error` is 0 on success, otherwise the errno of the call that
// refused; ENOENT also for a file that is no longer ours to say anything about (the first name is
// gone and the name at its own place is another file), which is not said. On a refusal both names
// are as they were, except `atOwnNameToo`. The three calls go through moveIo().
Refusal moveByBytes(const QByteArray &from, const QByteArray &to, const ScratchHold &held)
{
    MoveIo &io = moveIo();
    if (io.renameNoReplace(from.constData(), to.constData()) == 0)
        return Refusal();
    if (errno != EINVAL)
        return refusedWith(errno);
    if (io.link(from.constData(), to.constData()) != 0)
        return errno == EPERM ? refusedWith(EPERM, Reason::NoSecondNames) : refusedWith(errno);
    if (io.unlink(from.constData()) == 0)
        // The first name is gone. The file is put back only if the second name is the file held.
        return held.isAtBytes(to) ? Refusal() : refusedWith(ENOENT);
    const int why = errno;
    struct stat first { };
    if (::lstat(from.constData(), &first) != 0) {
        // Only a first name that is gone (ENOENT) counts as gone; for another reason it cannot be
        // looked at, and the refusal stands: nothing is taken back, and the file has two names
        // when the second one is the file held.
        if (errno != ENOENT) {
            Refusal unseen = refusedWith(why);
            unseen.atOwnNameToo = held.isAtBytes(to);
            return unseen;
        }
        return held.isAtBytes(to) ? Refusal() : refusedWith(ENOENT);
    }
    // The first name stays: take the second back, but only while it is still the file held.
    Refusal refusal = refusedWith(why);
    if (held.isAtBytes(to)) {
        io.unlink(to.constData());
        refusal.atOwnNameToo = held.isAtBytes(to); // refused: the file has two names
    }
    return refusal;
}

// The words for a refusal that is not a taken name (L-SETASIDE).
QString whyNotPutBack(const Refusal &refusal)
{
    QString words;
    if (refusal.reason == Reason::NoSecondNames)
        words = QStringLiteral("the disk cannot give a file a second name");
    else if (refusal.error == EACCES || refusal.error == EPERM)
        words = QStringLiteral("the folder could not be written");
    else if (refusal.error == EROFS)
        words = QStringLiteral("the disk is read-only");
    else
        words = QString::fromLocal8Bit(std::strerror(refusal.error));
    if (refusal.atOwnNameToo)
        words += QStringLiteral("; it is at its own name as well");
    return words;
}

struct Entry {
    QByteArray name;
    struct stat info { };
};

// The entries of a folder, each looked at without following a link. An unreadable folder gives
// nothing.
QList<Entry> entriesOf(const QByteArray &folder)
{
    QList<Entry> found;
    DIR *dir = ::opendir(folder.constData());
    if (!dir)
        return found;
    while (const dirent *item = ::readdir(dir)) {
        const QByteArray name(item->d_name);
        if (name == "." || name == "..")
            continue;
        Entry entry;
        entry.name = name;
        if (::fstatat(::dirfd(dir), item->d_name, &entry.info, AT_SYMLINK_NOFOLLOW) == 0)
            found.append(entry);
    }
    ::closedir(dir);
    return found;
}

struct Walk {
    qint64 ageNs = 0;
    // fix-u2a: every list counts files by the bytes of their names, so two names that read alike
    // as text (neither valid UTF-8) are two files.
    QSet<QByteArray> putBack;
    QSet<QByteArray> kept;
    QSet<QByteArray> removed;
    QSet<QByteArray> unchecked;
    QSet<QByteArray> leftoversUnchecked;
    QMap<QByteArray, QString> notPutBack; // waiting path, reason

    // True when `path` is still there (not following a link): a file that vanished meanwhile
    // is not one the scan could not check.
    static bool isThereBytes(const QByteArray &path)
    {
        struct stat info { };
        return ::lstat(path.constData(), &info) == 0;
    }

    // L-LEFTOVERS: a half-made file older than the age, held, still at its name, and then removed.
    void leftover(const QByteArray &path)
    {
        ScratchHold hold;
        if (!hold.takeBytes(path)) {
            // Held (EWOULDBLOCK): somebody is at work, not said. Anything else is not checked.
            if (!hold.refused() && isThereBytes(path))
                leftoversUnchecked.insert(path);
            return;
        }
        struct stat info { };
        if (::fstat(hold.fd(), &info) != 0 || !olderThan(info, ageNs) || !hold.isAtBytes(path))
            return;
        // 2g: a file with another name too (link count, read from the file held, above 1) is not
        // removed, since that name would go: it stays and is said as not checked.
        if (info.st_nlink > 1) {
            leftoversUnchecked.insert(path);
            return;
        }
        if (scratchIo().unlink(path.constData()) == 0)
            removed.insert(path);
    }

    void waiting(const QByteArray &folder)
    {
        const QByteArray above = folder.left(folder.lastIndexOf('/'));
        bool tookOne = false;
        for (const Entry &entry : entriesOf(folder)) {
            // Regular files only: a link, a folder or anything else is not ours.
            if (!S_ISREG(entry.info.st_mode) || !olderThan(entry.info, ageNs))
                continue;
            // fix-u1: held and moved by the bytes of the names, so a name that is not valid UTF-8
            // is put back as any other.
            const QByteArray fromBytes = folder + '/' + entry.name;
            const QByteArray toBytes = above + '/' + entry.name;
            // N2: Organise holds the file it set aside until it is trashed or put back. One
            // somebody holds is left where it is and not said; one that cannot be checked (it
            // cannot be opened, or the disk gives no locks) is left and said (fix-h2a2a). The one
            // put back is held while it moves.
            ScratchHold hold;
            if (!hold.takeBytes(fromBytes)) {
                if (!hold.refused() && isThereBytes(fromBytes))
                    unchecked.insert(fromBytes);
                continue;
            }
            if (!hold.isAtBytes(fromBytes))
                continue;
            // Never over a name that is taken: the move of O-SPARE does not replace, and a link
            // that leads nowhere is taken for it.
            const Refusal refusal = moveByBytes(fromBytes, toBytes, hold);
            const int refused = refusal.error;
            if (refused == 0) {
                putBack.insert(toBytes);
                tookOne = true;
            } else if (refusal.reason == Reason::Call
                && (refused == EEXIST || refused == ENOTEMPTY)) {
                kept.insert(fromBytes); // a file has its name
            } else if (refused != ENOENT) { // gone by then: not said
                notPutBack.insert(fromBytes, whyNotPutBack(refusal));
            }
        }
        struct stat own { };
        // A folder left empty goes, and rmdir refuses one that is not. One that nothing was
        // taken from is left while it is young: an Organise may be about to use it.
        if ((tookOne || (::lstat(folder.constData(), &own) == 0 && olderThan(own, ageNs))))
            ::rmdir(folder.constData());
    }

    void below(const QByteArray &folder)
    {
        for (const Entry &entry : entriesOf(folder)) {
            if (S_ISREG(entry.info.st_mode) && isLeftoverName(entry.name)) {
                // A young one is passed over before anything is asked of it, by the entry's ctime.
                if (olderThan(entry.info, ageNs))
                    leftover(folder + '/' + entry.name);
                continue;
            }
            if (!S_ISDIR(entry.info.st_mode))
                continue; // a link is never followed
            const QByteArray path = folder + '/' + entry.name;
            const QString met = QFile::decodeName(path);
            if (remote::isKeptCopy(met) || (entry.name == "files" && remote::leadsToKeptCopy(met)))
                continue; // RM-KEPT: nothing in a folder of kept copies is removed or moved
            if (isWaitingName(entry.name))
                waiting(path);
            else if (!entry.name.startsWith('.'))
                below(path);
        }
    }
};

}

Swept sweepSetAside(const QStringList &folders)
{
    Walk walk;
    walk.ageNs = leftoverAgeNs();
    QSet<QString> seen;
    for (const QString &folder : folders) {
        if (folder.isEmpty() || seen.contains(folder))
            continue;
        seen.insert(folder);
        // RM-KEPT: not a folder of kept copies, nor a link to one
        if (remote::isKeptCopy(folder) || remote::leadsToKeptCopy(folder))
            continue;
        walk.below(QFile::encodeName(folder));
    }
    // 2g: every path is said as NM-SHOWN, and ascending is the order of those texts (QString),
    // which is not the order of the bytes. Two names are two lines even when neither is UTF-8.
    const auto ascending = [](const QSet<QByteArray> &names) {
        QStringList out;
        for (const QByteArray &name : names)
            out.append(shownPath(name));
        out.sort();
        return out;
    };
    Swept swept;
    swept.putBack = ascending(walk.putBack);
    swept.kept = ascending(walk.kept);
    swept.removed = ascending(walk.removed);
    swept.unchecked = ascending(walk.unchecked);
    swept.leftoversUnchecked = ascending(walk.leftoversUnchecked);
    for (auto it = walk.notPutBack.cbegin(); it != walk.notPutBack.cend(); ++it)
        swept.notPutBack.append({ shownPath(it.key()), it.value() });
    std::sort(swept.notPutBack.begin(), swept.notPutBack.end(),
        [](const NotPutBackFile &a, const NotPutBackFile &b) { return a.waiting < b.waiting; });
    return swept;
}

QString realPathOf(const QString &waitingPath)
{
    const QFileInfo file(waitingPath);
    return QFileInfo(file.absolutePath()).absolutePath() + QLatin1Char('/') + file.fileName();
}

MoveIo::MoveIo()
    : renameNoReplace([](const char *from, const char *to) {
        return ::renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
    })
    , link([](const char *from, const char *to) { return ::link(from, to); })
    , unlink([](const char *path) { return ::unlink(path); })
{
}

MoveIo &moveIo()
{
    static MoveIo io;
    return io;
}

}
