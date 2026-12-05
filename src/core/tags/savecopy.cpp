#include "tags/savecopy.h"

#include <QFile>

#include <cerrno>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/fs.h>

namespace linuxbee::tags {

namespace {

const CopyIo *g_io = nullptr;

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
{
}

QString copyToNewFile(const QString &from, const QString &to, const CopyIo &io)
{
    // STUB (SAFE-COPY): as main.
    (void)io;
    return QFile::copy(from, to) ? QString() : QStringLiteral("the copy could not be made");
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
