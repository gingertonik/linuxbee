#include "names.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QStringDecoder>

#include <cerrno>
#include <cstring>
#include <ctime>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace linuxbee {

namespace {

// A decoder that reports errors, not a round trip through QString (as musicfiles.cpp does).
bool isValidUtf8(const QByteArray &name)
{
    // Stateless: a letter cut off at the end is an error, not held back for more bytes (fix-u1).
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    [[maybe_unused]] const QString decoded = decoder(name); // without this use, no error is seen
    return !decoder.hasError();
}

// The number of UTF-8 bytes of the character that starts at `at`, and how many QChars it takes.
qsizetype letterAt(const QString &text, qsizetype at, qsizetype *units)
{
    const bool pair
        = text.at(at).isHighSurrogate() && at + 1 < text.size() && text.at(at + 1).isLowSurrogate();
    *units = pair ? 2 : 1;
    return text.mid(at, *units).toUtf8().size();
}

}

QString scratchTail(const QString &fileName, int headBytes)
{
    constexpr qsizetype kLongest = 255;
    const QByteArray whole = fileName.toUtf8();
    if (whole.size() + headBytes <= kLongest)
        return fileName;
    // The extension, from the last dot, when it is 16 bytes or less.
    QString extension;
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot > 0 && fileName.mid(dot).toUtf8().size() <= 16)
        extension = fileName.mid(dot);
    const QString mark = QLatin1Char('~')
        + QString::fromLatin1(QCryptographicHash::hash(whole, QCryptographicHash::Sha1).toHex())
              .left(8)
        + extension;
    const qsizetype room = kLongest - headBytes - mark.toUtf8().size();
    QString head;
    qsizetype used = 0;
    for (qsizetype at = 0; at < fileName.size();) {
        qsizetype units = 1;
        const qsizetype bytes = letterAt(fileName, at, &units);
        if (used + bytes > room)
            break;
        head += fileName.mid(at, units);
        used += bytes;
        at += units;
    }
    return head + mark;
}

NotUtf8 notUtf8Where(const QString &path)
{
    const QStringList parts = QDir::cleanPath(QFileInfo(path).absoluteFilePath())
                                  .split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString folder = QStringLiteral("/");
    QString here;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        here += QLatin1Char('/') + parts.at(i);
        struct stat st;
        if (::lstat(QFile::encodeName(here).constData(), &st) == 0) {
            folder = here;
            continue;
        }
        if (errno != ENOENT)
            return NotUtf8::No; // not "not there": a folder that cannot be searched, a file as a
                                // folder
        // The first name that is not there. Look for it, by its bytes, in the folder above it.
        DIR *dir = ::opendir(QFile::encodeName(folder).constData());
        if (!dir)
            return NotUtf8::No;
        bool found = false;
        while (const dirent *entry = ::readdir(dir)) {
            const QByteArray name(entry->d_name);
            if (isValidUtf8(name))
                continue;
            if (QString::fromUtf8(name) == parts.at(i)) {
                found = true;
                break;
            }
        }
        ::closedir(dir);
        if (!found)
            return NotUtf8::No;
        return i + 1 == parts.size() ? NotUtf8::TheFile : NotUtf8::AFolder;
    }
    return NotUtf8::No;
}

// NM-SHOWN (2g): the bytes read as UTF-8 where valid (RFC 3629), each other byte as `\xHH`.
QString shownPath(const QByteArray &path)
{
    static const char hex[] = "0123456789ABCDEF";
    const auto byteAt = [&path](qsizetype at) { return static_cast<unsigned char>(path.at(at)); };
    const auto continuation
        = [&](qsizetype at, unsigned char low = 0x80, unsigned char high = 0xBF) {
              return at < path.size() && byteAt(at) >= low && byteAt(at) <= high;
          };
    QString shown;
    for (qsizetype at = 0; at < path.size();) {
        const unsigned char lead = byteAt(at);
        qsizetype length = 0; // the bytes of the valid letter that starts here, or 0
        if (lead < 0x80) {
            length = 1;
        } else if (lead >= 0xC2 && lead <= 0xDF) {
            length = continuation(at + 1) ? 2 : 0;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            // E0 takes A0..BF next (no overlong form), ED takes 80..9F (no surrogate).
            const unsigned char low = lead == 0xE0 ? 0xA0 : 0x80;
            const unsigned char high = lead == 0xED ? 0x9F : 0xBF;
            length = continuation(at + 1, low, high) && continuation(at + 2) ? 3 : 0;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            // F0 takes 90..BF next (no overlong form), F4 takes 80..8F (nothing above U+10FFFF).
            const unsigned char low = lead == 0xF0 ? 0x90 : 0x80;
            const unsigned char high = lead == 0xF4 ? 0x8F : 0xBF;
            length = continuation(at + 1, low, high) && continuation(at + 2) && continuation(at + 3)
                ? 4
                : 0;
        }
        if (length > 0) {
            shown += QString::fromUtf8(path.constData() + at, length);
            at += length;
        } else {
            shown += QLatin1String("\\x");
            shown += QLatin1Char(hex[lead >> 4]);
            shown += QLatin1Char(hex[lead & 0x0F]);
            ++at;
        }
    }
    return shown;
}

QString notUtf8Words(NotUtf8 where)
{
    switch (where) {
    case NotUtf8::TheFile:
        return QStringLiteral("its name is not valid UTF-8");
    case NotUtf8::AFolder:
        return QStringLiteral("the name of a folder in its path is not valid UTF-8");
    case NotUtf8::No:
        break;
    }
    return QString();
}

ScratchHold::ScratchHold(ScratchHold &&other) noexcept
    : m_fd(std::exchange(other.m_fd, -1))
{
}

ScratchHold &ScratchHold::operator=(ScratchHold &&other) noexcept
{
    if (this != &other) {
        release();
        m_fd = std::exchange(other.m_fd, -1);
    }
    return *this;
}

ScratchHold::~ScratchHold()
{
    release();
}

void ScratchHold::release()
{
    if (m_fd >= 0)
        ::close(m_fd);
    m_fd = -1;
}

void ScratchHold::unlock()
{
    if (m_fd >= 0)
        (void)scratchIo().flock(m_fd, LOCK_UN);
}

namespace {

// Takes the lock on `fd`. False when another holds it, or (unless `without`) when the lock cannot
// be asked for at all.
bool lockOf(int fd, bool without)
{
    if (scratchIo().flock(fd, LOCK_EX | LOCK_NB) == 0)
        return true;
    return without && errno != EWOULDBLOCK;
}

}

bool ScratchHold::take(const QString &path, bool without)
{
    return takeBytes(QFile::encodeName(path), without);
}

bool ScratchHold::takeBytes(const QByteArray &path, bool without)
{
    release();
    m_refused = false;
    const int fd
        = scratchIo().open(path.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0)
        return false;
    struct stat info { };
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        ::close(fd);
        return false;
    }
    if (!lockOf(fd, without)) {
        m_refused = errno == EWOULDBLOCK;
        ::close(fd);
        return false;
    }
    m_fd = fd;
    return true;
}

int ScratchHold::make(const QString &path, mode_t mode)
{
    release();
    const int fd = scratchIo().open(QFile::encodeName(path).constData(),
        O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0)
        return errno;
    // A file system with no locks is not a refusal; a lock refused on a file made just now
    // cannot be another's (nobody has its name yet), so any answer is taken as held.
    (void)lockOf(fd, true);
    m_fd = fd;
    return 0;
}

bool ScratchHold::isAt(const QString &path) const
{
    return isAtBytes(QFile::encodeName(path));
}

bool ScratchHold::isAtBytes(const QByteArray &path) const
{
    struct stat mine { };
    struct stat there { };
    return m_fd >= 0 && ::fstat(m_fd, &mine) == 0 && ::lstat(path.constData(), &there) == 0
        && mine.st_dev == there.st_dev && mine.st_ino == there.st_ino;
}

bool removeIfFree(const QString &path, qint64 olderThanNs)
{
    ScratchHold hold;
    if (!hold.take(path))
        return false;
    if (olderThanNs >= 0) {
        struct stat info { };
        timespec now { };
        if (::fstat(hold.fd(), &info) != 0 || ::clock_gettime(CLOCK_REALTIME, &now) != 0)
            return false;
        const qint64 changed = qint64(info.st_ctim.tv_sec) * 1000000000LL + info.st_ctim.tv_nsec;
        const qint64 current = qint64(now.tv_sec) * 1000000000LL + now.tv_nsec;
        if (current - changed <= olderThanNs)
            return false;
    }
    if (!hold.isAt(path))
        return false;
    // The name is checked and then removed: Linux removes by name only, so a file renamed onto it
    // in between goes in its place (tag-safe-save.md, "Known and left"; named, not closed).
    return scratchIo().unlink(QFile::encodeName(path).constData()) == 0;
}

QString notRemovedWords(int error)
{
    if (error == EACCES || error == EPERM)
        return QStringLiteral("the folder could not be written");
    if (error == EROFS)
        return QStringLiteral("the disk is read-only");
    return QString::fromLocal8Bit(std::strerror(error));
}

Freed sweepIfFree(const QString &path, qint64 olderThanNs, QString *why)
{
    return sweepIfFreeBytes(QFile::encodeName(path), olderThanNs, why);
}

Freed sweepIfFreeBytes(const QByteArray &bytes, qint64 olderThanNs, QString *why)
{
    struct stat seen { };
    if (::lstat(bytes.constData(), &seen) != 0 || !S_ISREG(seen.st_mode))
        return Freed::Left;
    const auto olderThan = [olderThanNs](const struct stat &info) {
        if (olderThanNs < 0)
            return true;
        timespec now { };
        if (::clock_gettime(CLOCK_REALTIME, &now) != 0)
            return false;
        const qint64 changed = qint64(info.st_ctim.tv_sec) * 1000000000LL + info.st_ctim.tv_nsec;
        const qint64 current = qint64(now.tv_sec) * 1000000000LL + now.tv_nsec;
        return current - changed > olderThanNs;
    };
    if (!olderThan(seen))
        return Freed::Left;
    ScratchHold hold;
    if (!hold.takeBytes(bytes)) {
        // Held (EWOULDBLOCK): somebody is at work, not said. Anything else, while the file is
        // still there, could not be checked.
        struct stat again { };
        if (!hold.refused() && ::lstat(bytes.constData(), &again) == 0)
            return Freed::NotChecked;
        return Freed::Left;
    }
    struct stat held { };
    if (::fstat(hold.fd(), &held) != 0 || !olderThan(held) || !hold.isAtBytes(bytes))
        return Freed::Left;
    // 2g: a file with another name too (its link count, read from the file held, is above 1)
    // is not removed, since that name would go with it: it stays and is said as not checked.
    if (held.st_nlink > 1)
        return Freed::NotChecked;
    if (scratchIo().unlink(bytes.constData()) == 0)
        return Freed::Removed;
    const int refused = errno;
    if (refused == ENOENT) // gone by then: not said
        return Freed::Left;
    if (why)
        *why = notRemovedWords(refused);
    return Freed::NotRemoved;
}

qint64 leftoverAgeNs()
{
    bool ok = false;
    const qint64 seconds = qEnvironmentVariable("LINUXBEE_LEFTOVER_AGE").toLongLong(&ok);
    return (ok && seconds >= 0 ? seconds : 600) * 1000000000LL;
}

// NM-SCRATCH-IO: the real calls (fix-h2a2a; written with the red, kept).
ScratchIo::ScratchIo()
    : open([](const char *path, int flags, mode_t mode) { return ::open(path, flags, mode); })
    , flock([](int fd, int operation) { return ::flock(fd, operation); })
    , unlink([](const char *path) { return ::unlink(path); })
{
}

ScratchIo &scratchIo()
{
    static ScratchIo calls;
    return calls;
}

}
