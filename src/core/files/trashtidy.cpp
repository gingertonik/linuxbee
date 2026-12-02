#include "files/trashtidy.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QtGlobal>

#include "files/names.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Contract: docs/spec/delete-files.md (FD-TIDY).
namespace linuxbee {

namespace {

constexpr qint64 kDefaultAgeSeconds = 600; // the freedesktop trash writes the record first

qint64 ageInSeconds()
{
    const QByteArray given = qgetenv("LINUXBEE_LEFTOVER_AGE");
    bool ok = false;
    const qint64 seconds = given.toLongLong(&ok);
    return ok && seconds >= 0 ? seconds : kDefaultAgeSeconds;
}

qint64 nanoseconds(const struct timespec &t)
{
    return qint64(t.tv_sec) * 1000000000 + t.tv_nsec;
}

const QByteArray kEnding = QByteArrayLiteral(".trashinfo");

// The names in the folder `fd` is open on, without a dot name. `fd` is left open.
QList<QByteArray> namesIn(int fd)
{
    QList<QByteArray> names;
    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0)
        return names;
    DIR *dir = ::fdopendir(copy);
    if (!dir) {
        ::close(copy);
        return names;
    }
    ::rewinddir(dir);
    while (const struct dirent *entry = ::readdir(dir)) {
        const QByteArray name(entry->d_name);
        if (name != "." && name != "..")
            names.append(name);
    }
    ::closedir(dir);
    return names;
}

// FD-TIDY-SPARE: whether `name` is `.lbrec-` and exactly six ASCII letters or digits.
bool isSpareName(const QByteArray &name)
{
    static const QByteArray head = QByteArrayLiteral(".lbrec-");
    if (name.size() != head.size() + 6 || !name.startsWith(head))
        return false;
    for (qsizetype i = head.size(); i < name.size(); ++i) {
        const char c = name.at(i);
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            return false;
    }
    return true;
}

// FD-TIDY-SPARE: removes the half-made record `name` of the `info` folder `infoFd` when it is a
// regular file (not a link), older than the age, not held by another, and still the file held.
// Any failure leaves it, unsaid. Removed while held.
bool removeSpare(int infoFd, const QByteArray &name, qint64 ageNs, qint64 nowNs)
{
    struct stat first;
    if (::fstatat(infoFd, name.constData(), &first, AT_SYMLINK_NOFOLLOW) != 0
        || !S_ISREG(first.st_mode)) {
        return false;
    }
    const int fd
        = ::openat(infoFd, name.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool removed = false;
    struct stat held;
    // A spare with a second name stays: that name would go with it.
    if (::fstat(fd, &held) == 0 && S_ISREG(held.st_mode) && held.st_nlink <= 1
        && nowNs - nanoseconds(held.st_ctim) > ageNs
        && scratchIo().flock(fd, LOCK_EX | LOCK_NB) == 0) {
        // The name must still name the file held.
        struct stat now;
        if (::fstatat(infoFd, name.constData(), &now, AT_SYMLINK_NOFOLLOW) == 0
            && now.st_dev == held.st_dev && now.st_ino == held.st_ino) {
            removed = ::unlinkat(infoFd, name.constData(), 0) == 0;
        }
    }
    ::close(fd); // lets go of the hold
    return removed;
}

// One trash, open on `trashFd` (closed here). Both folders are opened as entries of the trash that
// are not links; if either is not there, nothing is judged (a record cannot be said to have no
// file when `files` is unknown).
void tidyOne(int trashFd, const QString &trash, qint64 ageNs, qint64 nowNs, TrashTidy *result)
{
    if (trashFd < 0)
        return;
    const int filesFd = ::openat(trashFd, "files", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    const int infoFd = ::openat(trashFd, "info", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    ::close(trashFd);
    // 2g: the paths named are said as NM-SHOWN, from the bytes of the names.
    const QByteArray trashBytes = QFile::encodeName(trash);
    if (filesFd >= 0 && infoFd >= 0) {
        QStringList none;
        QStringList empty;
        for (const QByteArray &name : namesIn(infoFd)) {
            if (!name.endsWith(kEnding) || name.size() <= kEnding.size())
                continue;
            struct stat record;
            // Only a regular file is a record; a link or a folder of that name is not judged.
            if (::fstatat(infoFd, name.constData(), &record, AT_SYMLINK_NOFOLLOW) != 0
                || !S_ISREG(record.st_mode)) {
                continue;
            }
            const QByteArray bare = name.left(name.size() - kEnding.size());
            struct stat file;
            // lstat: a link or a folder of the name is a file that is there.
            if (::fstatat(filesFd, bare.constData(), &file, AT_SYMLINK_NOFOLLOW) == 0) {
                if (record.st_size == 0)
                    empty.append(shownPath(trashBytes + "/files/" + bare));
                continue;
            }
            // A record with a second name is left: the data lives on under the other name.
            if (record.st_nlink <= 1 && nowNs - nanoseconds(record.st_mtim) > ageNs
                && ::unlinkat(infoFd, name.constData(), 0) == 0) {
                ++result->removedRecords;
            }
        }
        for (const QByteArray &name : namesIn(filesFd)) {
            struct stat record;
            const QByteArray wanted = name + kEnding;
            // Any entry of that name in `info` is a record of some kind: not named here.
            if (::fstatat(infoFd, wanted.constData(), &record, AT_SYMLINK_NOFOLLOW) != 0
                && errno == ENOENT) {
                none.append(shownPath(trashBytes + "/files/" + name));
            }
        }
        none.sort();
        empty.sort();
        result->noRecord += none;
        result->emptyRecord += empty;
        for (const QByteArray &name : namesIn(infoFd)) {
            if (isSpareName(name) && removeSpare(infoFd, name, ageNs, nowNs))
                result->removedSpares.append(shownPath(trashBytes + "/info/" + name));
        }
    }
    if (filesFd >= 0)
        ::close(filesFd);
    if (infoFd >= 0)
        ::close(infoFd);
}

int openDir(int at, const char *name)
{
    return ::openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

// FD-TIDY-ROOT: the two trashes at the top of a disk, each opened from the step before without
// following a link: `.Trash` (sticky) then `$uid` (owned by the user), and `.Trash-$uid` (owned).
void tidyTop(const QString &top, qint64 ageNs, qint64 nowNs, TrashTidy *result)
{
    const int topFd
        = ::open(QFile::encodeName(top).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (topFd < 0)
        return;
    const QByteArray uid = QByteArray::number(qlonglong(::getuid()));
    const QString base = QDir::cleanPath(top);
    const int sharedFd = openDir(topFd, ".Trash");
    if (sharedFd >= 0) {
        struct stat shared;
        if (::fstat(sharedFd, &shared) == 0 && (shared.st_mode & S_ISVTX)) {
            const int ownFd = openDir(sharedFd, uid.constData());
            struct stat own;
            if (ownFd >= 0 && ::fstat(ownFd, &own) == 0 && own.st_uid == ::getuid()) {
                tidyOne(ownFd, base + QStringLiteral("/.Trash/") + QString::fromLatin1(uid), ageNs,
                    nowNs, result);
            } else if (ownFd >= 0) {
                ::close(ownFd);
            }
        }
        ::close(sharedFd);
    }
    const QByteArray ownName = QByteArrayLiteral(".Trash-") + uid;
    const int ownFd = openDir(topFd, ownName.constData());
    if (ownFd >= 0) {
        struct stat own;
        if (::fstat(ownFd, &own) == 0 && own.st_uid == ::getuid())
            tidyOne(ownFd, base + QLatin1Char('/') + QString::fromLatin1(ownName), ageNs, nowNs,
                result);
        else
            ::close(ownFd);
    }
    ::close(topFd);
}

// The data folder's trash `home` (opened as it always was), then each top.
TrashTidy tidyAll(const QString &home, const QStringList &tops)
{
    TrashTidy result;
    struct timespec now;
    ::clock_gettime(CLOCK_REALTIME, &now);
    const qint64 ageNs = ageInSeconds() * 1000000000;
    const qint64 nowNs = nanoseconds(now);
    tidyOne(::open(QFile::encodeName(home).constData(), O_RDONLY | O_DIRECTORY), home, ageNs, nowNs,
        &result);
    for (const QString &top : tops)
        tidyTop(top, ageNs, nowNs, &result);
    result.removedSpares.sort();
    return result;
}

}

TrashTidy tidyTrashesFor(const QStringList &paths)
{
    const QString dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dataHome.isEmpty())
        return TrashTidy();
    QStringList tops;
    for (const QString &given : paths) {
        if (given.isEmpty())
            continue;
        const QString path = QDir::cleanPath(QFileInfo(given).absoluteFilePath());
        struct stat st;
        // A regular file only: a link, a folder or nothing at the path sends no one to a trash.
        if (::lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        const QString folder = QFileInfo(QFileInfo(path).absolutePath()).canonicalFilePath();
        if (folder.isEmpty())
            continue;
        const QString top = QStorageInfo(folder).rootPath();
        if (!top.isEmpty() && !tops.contains(top))
            tops.append(top);
    }
    if (tops.isEmpty())
        return TrashTidy();
    return tidyAll(dataHome + QStringLiteral("/Trash"), tops);
}

TrashTidy tidyTrashesAt(const QString &home, const QString &top)
{
    return tidyAll(home, top.isEmpty() ? QStringList() : QStringList { top });
}

}
