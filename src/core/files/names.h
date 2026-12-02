#pragma once
#include <QByteArray>
#include <QString>

#include <functional>

#include <sys/stat.h>
#include <sys/types.h>

// Names that are too long for a scratch name, and names that are not UTF-8.
// Contract: docs/spec/tag-safe-save.md (NM-SCRATCH) and docs/spec/delete-files.md (NM-UTF8).
namespace linuxbee {

// L-OPEN-LEFTOVERS, Y-LEFTOVERS (fix-u2b): a half-made file the sweep checked and found free and
// old, whose removal was refused: where it is, and the reason's words.
struct NotRemovedFile {
    QString path;
    QString why;
};

// NM-SCRATCH: the file's name as it goes into a scratch name that has `headBytes` bytes before it
// (".lbpart-" + six letters + "-" is 15). A name that fits in 255 bytes with them is returned as
// it is. A longer one becomes: its start, cut between two characters, then "~" and the first
// eight hex digits of the SHA-1 of the whole name's bytes, then its extension (from the last dot)
// when that is 16 bytes or less. The result and `headBytes` together are at most 255 bytes.
QString scratchTail(const QString &fileName, int headBytes);

// NM-UTF8: for a path at which nothing is, whether the first name of it that is not there is the
// stand-in reading (U+FFFD for each bad byte) of an entry in the folder above it whose name is not
// valid UTF-8. `No` also for a path that is there, and for any other reason it is not.
enum class NotUtf8 { No, TheFile, AFolder };
NotUtf8 notUtf8Where(const QString &path);

// The words for TheFile and AFolder (an empty string for No).
QString notUtf8Words(NotUtf8 where);
// NM-SHOWN (2g): a path as it is said to a person. Its bytes read as UTF-8 where they are valid
// (RFC 3629); each byte that does not begin a valid character there is written `\xHH` (two
// capital hex digits), and reading goes on at the next byte.
QString shownPath(const QByteArray &path);

// L-OPEN-LEFTOVERS, Y-LEFTOVERS: the age, in nanoseconds, that a leftover must be older than:
// LINUXBEE_LEFTOVER_AGE seconds, or 600.
qint64 leftoverAgeNs();

// NM-SCRATCH-IO (tag-safe-save.md): the calls ScratchHold and removeIfFree make, process-wide. For
// tests only; nothing decides by it. A test that changes a member puts the default back afterwards.
struct ScratchIo {
    std::function<int(const char *path, int flags, mode_t mode)> open;
    std::function<int(int fd, int operation)> flock;
    std::function<int(const char *path)> unlink;
    ScratchIo(); // the real calls
};
ScratchIo &scratchIo();

// NM-SCRATCH-HOLD: a file held with flock(2), exclusive, for as long as the object has it. The
// hold belongs to the open file description, so closing it (release, or the end of the object)
// lets go, and a second open of the same file, in this process or another, is refused the lock.
class ScratchHold {
public:
    ScratchHold() = default;
    ScratchHold(const ScratchHold &) = delete;
    ScratchHold &operator=(const ScratchHold &) = delete;
    ScratchHold(ScratchHold &&other) noexcept;
    ScratchHold &operator=(ScratchHold &&other) noexcept;
    ~ScratchHold();

    // Opens `path` without following a link or waiting, and takes the lock without waiting.
    // False when it cannot be opened, is not a regular file, or somebody holds it. With
    // `without`, a file system that has no such locks (the lock fails for another reason than
    // being held) is not a refusal: the file stays open and counts as held, so that
    // `isAt` still tells it from another file. A cleaner passes false: any refusal means held.
    bool take(const QString &path, bool without = false);
    // The same, for a name given as its bytes (fix-u1: a name that is not valid UTF-8 has no text
    // that names it). `take` calls this with the path's bytes.
    bool takeBytes(const QByteArray &path, bool without = false);

    // Makes a new regular file at `path` (O_CREAT | O_EXCL | O_NOFOLLOW, `mode`) and holds it.
    // 0 on success, otherwise the errno of the call that failed (EEXIST: the name is taken).
    int make(const QString &path, mode_t mode);

    bool held() const { return m_fd >= 0; }
    // After a `take` that returned false: true when another holds the file (the lock was
    // refused), false when it could not be opened for the hold at all.
    bool refused() const { return m_refused; }
    int fd() const { return m_fd; }

    // Whether the name `path` (not following a link) is the file held: same device and number.
    bool isAt(const QString &path) const;
    // The same, for a name given as its bytes; `isAt` calls this.
    bool isAtBytes(const QByteArray &path) const;

    // Lets go of the lock but keeps the file open (flock LOCK_UN): the descriptor still tells the
    // file from another at the same name (`isAt`). C-CLEAN, before the tags are carried.
    void unlock();

    // Lets go of the file.
    void release();

private:
    int m_fd = -1;
    bool m_refused = false;
};

// L-LEFTOVERS and NM-SCRATCH-HOLD: removes the file at `path` when it opens without following a
// link and is a regular file; it can be held (flock, not waiting); its last change (ctime) is
// more than `olderThanNs` nanoseconds ago (a negative number: no age is asked); and the name
// still names the file held. It is removed while held. False, and nothing removed, for any
// other answer, so a file somebody holds, a link, a folder and a young file all stay.
bool removeIfFree(const QString &path, qint64 olderThanNs = -1);

// L-OPEN-LEFTOVERS, Y-LEFTOVERS (fix-h2a2f): what a sweep made of one half-made file. `Removed`: it
// was removed, held. `Left`: it stays and is not said (somebody holds it, EWOULDBLOCK; or it is a
// link, not regular, too young, gone, or not the file held). `NotChecked`: it is an old regular
// file that stays because it could not be checked for any other reason (it cannot be opened, or
// the disk gives no locks), which is said. `NotRemoved` (fix-u2b): it was checked, free and old,
// and the removal was refused (one gone by then is `Left`); said, with the reason's words.
enum class Freed { Removed, Left, NotChecked, NotRemoved };

// As removeIfFree, but says which way a file that stays stays. The age, when asked, is asked first
// of the entry itself (lstat, no link followed). With `why`, a `NotRemoved` answer fills it with
// notRemovedWords of the refusal.
Freed sweepIfFree(const QString &path, qint64 olderThanNs = -1, QString *why = nullptr);

// 2g: the same for a path given as its bytes (the file is looked at, held and removed by them, so a
// name that is not valid UTF-8 is swept as any other). A file whose link count, read from the file
// held, is above 1 has another name too: it is not removed, and is `NotChecked`. `sweepIfFree`
// calls this with the path's bytes.
Freed sweepIfFreeBytes(const QByteArray &path, qint64 olderThanNs = -1, QString *why = nullptr);

// L-OPEN-LEFTOVERS (fix-u2b): the reason's words for a refused removal, as L-SETASIDE has them:
// `the folder could not be written` for EACCES and EPERM, `the disk is read-only` for EROFS,
// otherwise the system's own.
QString notRemovedWords(int error);

}
