// LOCKED ACCEPTANCE TEST (a file the scan could not check is left and said; fix-h2a2a). Written by
// the reviewer, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SETASIDE, L-LEFTOVERS) and tag-safe-save.md
// (NM-SCRATCH-HOLD, ScratchIo). On a disk with no `flock` (NFS answers EBADF for LOCK_EX on a file
// opened to read; others ENOLCK) or for a file that cannot be opened, the scan cannot tell whether
// somebody is at work on a waiting or half-made file. It leaves it where it is and says so, every
// scan; only a file somebody holds (EWOULDBLOCK) is left unsaid. A disk without locks is played by
// the ScratchIo seam: its `flock` answers with the error. LINUXBEE_LEFTOVER_AGE is 0, except in the
// row that checks the age. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"

using namespace linuxbee;

namespace {

const QDateTime kNow = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);

ScanOptions options()
{
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = kNow;
    return o;
}

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArrayLiteral("<cannot open>");
}

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool there(const QString &path)
{
    struct stat info { };
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
}

// A disk with no locks, for as long as the object lives: every flock answers `error`.
struct NoLocks {
    std::function<int(int, int)> saved = scratchIo().flock;
    explicit NoLocks(int error)
    {
        scratchIo().flock = [error](int, int) {
            errno = error;
            return -1;
        };
    }
    ~NoLocks() { scratchIo().flock = saved; }
    NoLocks(const NoLocks &) = delete;
    NoLocks &operator=(const NoLocks &) = delete;
};

// The test's own hold on a file, as another program's (the real call, not the seam).
struct Held {
    int fd = -1;
    explicit Held(const QString &path)
    {
        fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            fd = -1;
        }
    }
    ~Held()
    {
        if (fd >= 0)
            ::close(fd);
    }
    Held(const Held &) = delete;
    Held &operator=(const Held &) = delete;
};

}

class LibraryScanUncheckedTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aSetAsideOnADiskWithoutLocksIsLeftAndSaid_data();
    void aSetAsideOnADiskWithoutLocksIsLeftAndSaid();
    void aSetAsideSomebodyHoldsIsStillNotSaid();
    void aSetAsideThatCannotBeOpenedIsLeftAndSaid();
    void aLeftoverOnADiskWithoutLocksIsLeftAndSaid();
    void aYoungLeftoverIsNotSaid();
    void aLeftoverThatCannotBeOpenedIsLeftAndSaid();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_music;
    std::unique_ptr<Library> m_library;
};

void LibraryScanUncheckedTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_music = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/music");
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/a")));
    m_library = Library::open(m_dir->path() + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void LibraryScanUncheckedTest::cleanup()
{
    m_library.reset();
    if (m_dir) {
        for (const QString &left : { m_music + QStringLiteral("/a/.linuxbee-replaced-1/old.flac"),
                 m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3") })
            QFile::setPermissions(left, QFile::ReadOwner | QFile::WriteOwner);
    }
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void LibraryScanUncheckedTest::aSetAsideOnADiskWithoutLocksIsLeftAndSaid_data()
{
    QTest::addColumn<int>("error");
    QTest::newRow("ENOLCK") << int(ENOLCK);
    QTest::newRow("EBADF, as NFS answers") << int(EBADF);
}

void LibraryScanUncheckedTest::aSetAsideOnADiskWithoutLocksIsLeftAndSaid()
{
    // Whether Organise is at work on it cannot be told: it is not put back, and it is said.
    QFETCH(int, error);
    const QString waiting = m_music + QStringLiteral("/a/.linuxbee-replaced-1");
    QVERIFY(put(waiting + QStringLiteral("/old.flac"), "the old one"));
    const NoLocks noLocks(error);
    const ScanReport r = m_library->scan({ m_music }, options());
    QVERIFY(r.refused.isEmpty());
    QCOMPARE(bytesOf(waiting + QStringLiteral("/old.flac")), QByteArray("the old one"));
    QVERIFY(!there(m_music + QStringLiteral("/a/old.flac")));
    QCOMPARE(r.setAsideUnchecked, QStringList({ waiting + QStringLiteral("/old.flac") }));
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideKept, QStringList());
}

void LibraryScanUncheckedTest::aSetAsideSomebodyHoldsIsStillNotSaid()
{
    // N2 as before: one somebody holds is Organise at work; it is left and not said.
    const QString waiting = m_music + QStringLiteral("/a/.linuxbee-replaced-1");
    QVERIFY(put(waiting + QStringLiteral("/old.flac"), "the old one"));
    const Held hold(waiting + QStringLiteral("/old.flac"));
    QVERIFY(hold.fd >= 0);
    const ScanReport r = m_library->scan({ m_music }, options());
    QCOMPARE(bytesOf(waiting + QStringLiteral("/old.flac")), QByteArray("the old one"));
    QCOMPARE(r.setAsideUnchecked, QStringList());
    QCOMPARE(r.setAsidePutBack, QStringList());
}

void LibraryScanUncheckedTest::aSetAsideThatCannotBeOpenedIsLeftAndSaid()
{
    // Organise sets aside, unheld, a file it cannot open (mode 000). The scan cannot open it to
    // check either: it is left, and said.
    const QString waiting = m_music + QStringLiteral("/a/.linuxbee-replaced-1");
    const QString old = waiting + QStringLiteral("/old.flac");
    QVERIFY(put(old, "the old one"));
    QVERIFY(QFile::setPermissions(old, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(old).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 000 (root?)");
    const ScanReport r = m_library->scan({ m_music }, options());
    QVERIFY(there(old));
    QVERIFY(!there(m_music + QStringLiteral("/a/old.flac")));
    QCOMPARE(r.setAsideUnchecked, QStringList({ old }));
}

void LibraryScanUncheckedTest::aLeftoverOnADiskWithoutLocksIsLeftAndSaid()
{
    const QString leftover = m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    const NoLocks noLocks(ENOLCK);
    const ScanReport r = m_library->scan({ m_music }, options());
    QCOMPARE(bytesOf(leftover), QByteArray("half"));
    QCOMPARE(r.leftoversRemoved, QStringList());
    QCOMPARE(r.leftoversUnchecked, QStringList({ leftover }));
}

void LibraryScanUncheckedTest::aYoungLeftoverIsNotSaid()
{
    // A young one is passed over before anything is asked of it, as a conversion at work would be.
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    const QString leftover = m_music + QStringLiteral("/a/.lbsave-abc123-x.flac");
    QVERIFY(put(leftover, "half"));
    const NoLocks noLocks(ENOLCK);
    const ScanReport r = m_library->scan({ m_music }, options());
    QCOMPARE(bytesOf(leftover), QByteArray("half"));
    QCOMPARE(r.leftoversUnchecked, QStringList());
}

void LibraryScanUncheckedTest::aLeftoverThatCannotBeOpenedIsLeftAndSaid()
{
    const QString leftover = m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    QVERIFY(QFile::setPermissions(leftover, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(leftover).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 000 (root?)");
    const ScanReport r = m_library->scan({ m_music }, options());
    QVERIFY(there(leftover));
    QCOMPARE(r.leftoversUnchecked, QStringList({ leftover }));
}

QTEST_GUILESS_MAIN(LibraryScanUncheckedTest)
#include "tst_library_scan_unchecked.moc"
