#include "files/trashtidy.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QtGlobal>

#include <algorithm>
#include <cerrno>
#include <cstdlib>

#include <dirent.h>
#include <fcntl.h>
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

// One trash. Both folders are opened as entries of the trash that are not links; if either is not
// there, nothing is judged (a record cannot be said to have no file when `files` is unknown).
void tidyOne(const QString &trash, qint64 ageNs, qint64 nowNs, TrashTidy *result)
{
    const int trashFd = ::open(QFile::encodeName(trash).constData(), O_RDONLY | O_DIRECTORY);
    if (trashFd < 0)
        return;
    const int filesFd = ::openat(trashFd, "files", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    const int infoFd = ::openat(trashFd, "info", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    ::close(trashFd);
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
                    empty.append(trash + QStringLiteral("/files/") + QFile::decodeName(bare));
                continue;
            }
            if (nowNs - nanoseconds(record.st_mtim) > ageNs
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
                none.append(trash + QStringLiteral("/files/") + QFile::decodeName(name));
            }
        }
        none.sort();
        empty.sort();
        result->noRecord += none;
        result->emptyRecord += empty;
    }
    if (filesFd >= 0)
        ::close(filesFd);
    if (infoFd >= 0)
        ::close(infoFd);
}

}

TrashTidy tidyTrashesFor(const QStringList &paths)
{
    TrashTidy result;
    const QString dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dataHome.isEmpty())
        return result;
    QStringList trashes;
    QSet<QString> seen;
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
        for (const QString &one : trashesFor(folder, dataHome + QStringLiteral("/Trash"))) {
            if (!seen.contains(one)) {
                seen.insert(one);
                trashes.append(one);
            }
        }
    }
    if (trashes.isEmpty())
        return result;
    struct timespec now;
    ::clock_gettime(CLOCK_REALTIME, &now);
    const qint64 ageNs = ageInSeconds() * 1000000000;
    for (const QString &trash : trashes)
        tidyOne(trash, ageNs, nanoseconds(now), &result);
    return result;
}


// TO BE BUILT (fix-h2a2b): tidies nothing yet.
TrashTidy tidyTrashesAt(const QString &home, const QString &top)
{
    Q_UNUSED(home);
    Q_UNUSED(top);
    return TrashTidy();
}

}
