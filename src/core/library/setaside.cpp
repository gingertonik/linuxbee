#include "library/setaside.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSet>

#include <ctime>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "organise/transfer.h"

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

    // True when `path` is still there (not following a link): a file that vanished meanwhile
    // is not one the scan could not check.
    static bool isThere(const QString &path)
    {
        struct stat info { };
        return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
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
            const QString from = QFile::decodeName(folder + '/' + entry.name);
            const QString to = QFile::decodeName(above + '/' + entry.name);
            // N2: Organise holds the file it set aside until it is trashed or put back. One
            // somebody holds is left where it is and not said; one that cannot be checked (it
            // cannot be opened, or the disk gives no locks) is left and said (fix-h2a2a). The one
            // put back is held while it moves.
            ScratchHold hold;
            if (!hold.take(from)) {
                if (!hold.refused() && isThere(from))
                    unchecked.insert(from);
                continue;
            }
            if (!hold.isAt(from))
                continue;
            // Never over a name that is taken: the move of O-SPARE does not replace, and a link
            // that leads nowhere is taken for it.
            if (organise::transferFile(from, to, true).isEmpty()) {
                putBack.insert(to);
                tookOne = true;
            } else {
                kept.insert(from);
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

}
