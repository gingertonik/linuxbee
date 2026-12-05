#pragma once
#include <QString>

#include <functional>

#include <sys/stat.h>
#include <sys/types.h>

// WS-COPY: the copy a save makes beside the file. Contract: docs/spec/tag-safe-save.md (WS-COPY).
namespace linuxbee::tags {

// The system calls a copy makes, so that a test can see them and make any one fail. Each answers
// as the call of its name does. A default-made CopyIo is the real calls.
struct CopyIo {
    std::function<int(const char *path, int flags, mode_t mode)> open;
    std::function<int(int to, int from)> clone; // ioctl(FICLONE)
    std::function<ssize_t(int fd, void *buffer, size_t size)> read;
    std::function<ssize_t(int fd, const void *buffer, size_t size)> write;
    std::function<int(int fd, struct stat *info)> fstat;
    std::function<int(const char *path, struct stat *info)> lstat;
    std::function<int(const char *path)> unlink;
    std::function<int(int fd)> close;
    std::function<int(int fd, mode_t mode)> fchmod; // SAFE-COPY-2

    CopyIo(); // the real calls
};

// WS-COPY: `from` copied to the new file `to`, made here and only here: never through or over
// anything at `to`. The disk is asked to share the bytes first (btrfs, XFS); otherwise they are
// copied. Empty on success; otherwise why, and nothing made here is left at `to`.
QString copyToNewFile(const QString &from, const QString &to, const CopyIo &io = CopyIo());

// WS-COPY, for tests: the calls every copy a save makes goes through (nullptr: the real ones).
void setSaveCopyIo(const CopyIo *io);
const CopyIo &saveCopyIo();

}
