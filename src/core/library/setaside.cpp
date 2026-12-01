#include "library/setaside.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMap>
#include <QSet>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"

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

// L-SETASIDE (fix-u1): gives a waiting file its name back by the bytes of both names: the
// never-replacing rename, or where the disk does not know it (EINVAL) a second name (link, which
// never replaces) and then the first taken away. Never a copy. 0 on success, otherwise the errno
// of the call that refused; on a refusal both names are as they were.
int moveByBytes(const QByteArray &from, const QByteArray &to)
{
    if (::renameat2(AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE) == 0)
        return 0;
    if (errno != EINVAL)
        return errno;
    if (::link(from.constData(), to.constData()) != 0)
        return errno;
    if (::unlink(from.constData()) == 0)
        return 0;
    // The first name stays: take the second back, but only while it is still the same file.
    const int why = errno;
    struct stat a { }, b { };
    if (::lstat(from.constData(), &a) == 0 && ::lstat(to.constData(), &b) == 0
        && a.st_dev == b.st_dev && a.st_ino == b.st_ino)
        ::unlink(to.constData());
    return why;
}

// The words for a refusal that is not a taken name (L-SETASIDE).
QString whyNotPutBack(int error)
{
    if (error == EACCES || error == EPERM)
        return QStringLiteral("the folder could not be written");
    if (error == EROFS)
        return QStringLiteral("the disk is read-only");
    return QString::fromLocal8Bit(std::strerror(error));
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
    QSet<QString> putBack;
    QSet<QString> kept;
    QSet<QString> removed;
    QSet<QString> unchecked;
    QSet<QString> leftoversUnchecked;
    QMap<QString, QString> notPutBack; // waiting path, reason

    // True when `path` is still there (not following a link): a file that vanished meanwhile
    // is not one the scan could not check.
    static bool isThere(const QString &path)
    {
        struct stat info { };
        return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
    }

    static bool isThereBytes(const QByteArray &path)
    {
        struct stat info { };
        return ::lstat(path.constData(), &info) == 0;
    }

    // L-LEFTOVERS: a half-made file older than the age, held, still at its name, and then removed.
    void leftover(const QString &path)
    {
        ScratchHold hold;
        if (!hold.take(path)) {
            // Held (EWOULDBLOCK): somebody is at work, not said. Anything else is not checked.
            if (!hold.refused() && isThere(path))
                leftoversUnchecked.insert(path);
            return;
        }
        struct stat info { };
        if (::fstat(hold.fd(), &info) != 0 || !olderThan(info, ageNs) || !hold.isAt(path))
            return;
        if (scratchIo().unlink(QFile::encodeName(path).constData()) == 0)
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
            const QString from = QFile::decodeName(fromBytes);
            const QString to = QFile::decodeName(toBytes);
            // N2: Organise holds the file it set aside until it is trashed or put back. One
            // somebody holds is left where it is and not said; one that cannot be checked (it
            // cannot be opened, or the disk gives no locks) is left and said (fix-h2a2a). The one
            // put back is held while it moves.
            ScratchHold hold;
            if (!hold.takeBytes(fromBytes)) {
                if (!hold.refused() && isThereBytes(fromBytes))
                    unchecked.insert(from);
                continue;
            }
            if (!hold.isAtBytes(fromBytes))
                continue;
            // Never over a name that is taken: the move of O-SPARE does not replace, and a link
            // that leads nowhere is taken for it.
            const int refused = moveByBytes(fromBytes, toBytes);
            if (refused == 0) {
                putBack.insert(to);
                tookOne = true;
            } else if (refused == EEXIST || refused == ENOTEMPTY) {
                kept.insert(from); // a file has its name
            } else if (refused != ENOENT) { // gone by then: not said
                notPutBack.insert(from, whyNotPutBack(refused));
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
                    leftover(QFile::decodeName(folder + '/' + entry.name));
                continue;
            }
            if (!S_ISDIR(entry.info.st_mode))
                continue; // a link is never followed
            const QByteArray path = folder + '/' + entry.name;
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
        walk.below(QFile::encodeName(folder));
    }
    Swept swept;
    swept.putBack = QStringList(walk.putBack.cbegin(), walk.putBack.cend());
    swept.kept = QStringList(walk.kept.cbegin(), walk.kept.cend());
    swept.removed = QStringList(walk.removed.cbegin(), walk.removed.cend());
    swept.unchecked = QStringList(walk.unchecked.cbegin(), walk.unchecked.cend());
    swept.leftoversUnchecked
        = QStringList(walk.leftoversUnchecked.cbegin(), walk.leftoversUnchecked.cend());
    for (auto it = walk.notPutBack.cbegin(); it != walk.notPutBack.cend(); ++it) // ascending by key
        swept.notPutBack.append({ it.key(), it.value() });
    swept.putBack.sort();
    swept.kept.sort();
    swept.removed.sort();
    swept.unchecked.sort();
    swept.leftoversUnchecked.sort();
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
