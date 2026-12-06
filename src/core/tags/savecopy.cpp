#include "tags/savecopy.h"

#include <QByteArray>
#include <QFile>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/fs.h>

namespace linuxbee::tags {

namespace {

const CopyIo *g_io = nullptr;

// WORDS-COPY: why a copy could not be made, from the errno saved at the failure.
QString copyWords(int why)
{
    if (why == EACCES || why == EPERM)
        return QStringLiteral("the folder could not be written");
    if (why == EROFS)
        return QStringLiteral("the disk is read-only");
    if (why == ENOSPC)
        return QStringLiteral("the disk is full");
    return QString::fromLocal8Bit(std::strerror(why));
}

}

CopyIo::CopyIo()
    : open([](const char *path, int flags, mode_t mode) { return ::open(path, flags, mode); })
    , clone([](int to, int from) { return ::ioctl(to, FICLONE, from); })
    , read([](int fd, void *buffer, size_t size) { return ::read(fd, buffer, size); })
    , write([](int fd, const void *buffer, size_t size) { return ::write(fd, buffer, size); })
    , fstat([](int fd, struct stat *info) { return ::fstat(fd, info); })
    , lstat([](const char *path, struct stat *info) { return ::lstat(path, info); })
    , unlink([](const char *path) { return ::unlink(path); })
    , close([](int fd) { return ::close(fd); })
    , fchmod([](int fd, mode_t mode) { return ::fchmod(fd, mode); })
{
}

QString copyToNewFile(const QString &from, const QString &to, const CopyIo &io)
{
    const QByteArray source = QFile::encodeName(from);
    const QByteArray target = QFile::encodeName(to);

    const int in = io.open(source.constData(), O_RDONLY | O_CLOEXEC, 0);
    if (in < 0) {
        const int why = errno;
        if (why == EACCES || why == EPERM)
            return QStringLiteral("the file could not be read");
        return copyWords(why);
    }
    struct stat sourceInfo { };
    if (io.fstat(in, &sourceInfo) != 0) {
        const int why = errno;
        io.close(in);
        return copyWords(why);
    }

    // WS-COPY: a new file, made here and only here. Anything at the name (a file, a link, a link
    // to nothing) refuses the copy: it is not opened, written or removed.
    const int out = io.open(target.constData(),
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, sourceInfo.st_mode & 07777);
    if (out < 0) {
        const int why = errno;
        io.close(in);
        if (why == EEXIST)
            return QStringLiteral("another file is at the copy's name");
        return copyWords(why);
    }

    // SAFE-COPY-2, WS-COPY: the mode is the source's exactly, set before any byte goes in (the
    // mode given to open passed through the umask). A mode that cannot be set never fails the copy.
    io.fchmod(out, sourceInfo.st_mode & 07777);

    // The file made here, to be told from whatever may stand at the name later.
    struct stat made { };
    int why = 0;
    bool ok = io.fstat(out, &made) == 0;
    if (!ok)
        why = errno;
    if (ok) {
        // The disk is asked to share the bytes first; where it cannot, they are copied.
        if (io.clone(out, in) != 0) {
            QByteArray buffer(1024 * 1024, Qt::Uninitialized);
            for (;;) {
                const ssize_t got = io.read(in, buffer.data(), size_t(buffer.size()));
                if (got < 0 && errno == EINTR)
                    continue;
                if (got < 0) {
                    why = errno;
                    ok = false;
                    break;
                }
                if (got == 0)
                    break;
                ssize_t done = 0;
                while (done < got) {
                    const ssize_t put
                        = io.write(out, buffer.constData() + done, size_t(got - done));
                    if (put < 0 && errno == EINTR)
                        continue;
                    if (put <= 0) {
                        why = put < 0 ? errno : EIO;
                        ok = false;
                        break;
                    }
                    done += put;
                }
                if (!ok)
                    break;
            }
        }
    }
    io.close(in);
    if (io.close(out) != 0 && ok) {
        why = errno;
        ok = false;
    }
    if (ok)
        return QString();

    // A failed copy takes away its own file only: the name goes while it still leads to the very
    // file made here (same device and inode).
    struct stat now { };
    if (io.lstat(target.constData(), &now) == 0 && now.st_dev == made.st_dev
        && now.st_ino == made.st_ino)
        io.unlink(target.constData());
    return copyWords(why);
}

void setSaveCopyIo(const CopyIo *io)
{
    g_io = io;
}

const CopyIo &saveCopyIo()
{
    static const CopyIo real;
    return g_io ? *g_io : real;
}

}
