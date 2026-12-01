// LOCKED ACCEPTANCE TEST (the put-back's second-name path keeps every file; names that read alike
// are counted as two; a refused store still says what was not put back; fix-u2a). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SETASIDE). The review of fix-u1, item 4: no locked row
// reached the second-name path (a disk with no never-replacing rename answers EINVAL), so making
// the second name after taking the first away (R2) lost the file, and only an LD_PRELOAD probe saw
// it; R3 (the second name not taken back) and R4 (the path dropped) likewise. Here the seam
// `setaside::moveIo()` answers for the rename, the second name and the taking away, where a row
// says; every other call is the real one. Item 5: a first name already gone after a refusal is a
// file put back, and a second name refused with EPERM is a disk without them. Item 2: the lists
// were kept by the names read as text, so two names that are not UTF-8 and read alike were said
// as one. R5: the words for a read-only disk. R6: a refused store kept them. LINUXBEE_LEFTOVER_AGE
// is 0. Every file is made here, by its bytes.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>
#include <functional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"
#include "library/setaside.h"

using namespace linuxbee;

namespace {

ScanOptions options()
{
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    return o;
}

bool makeFile(const QByteArray &path, const QByteArray &bytes)
{
    const int fd = ::open(path.constData(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0)
        return false;
    const bool wrote = ::write(fd, bytes.constData(), size_t(bytes.size())) == bytes.size();
    return ::close(fd) == 0 && wrote;
}

QByteArray bytesAt(const QByteArray &path)
{
    QByteArray out;
    const int fd = ::open(path.constData(), O_RDONLY);
    if (fd < 0)
        return QByteArrayLiteral("<none>");
    char buffer[256];
    ssize_t got = 0;
    while ((got = ::read(fd, buffer, sizeof buffer)) > 0)
        out.append(buffer, got);
    ::close(fd);
    return out;
}

bool there(const QByteArray &path)
{
    struct stat info { };
    return ::lstat(path.constData(), &info) == 0;
}

// How many names the file has: 1 for a file put back whole, or kept whole.
int names(const QByteArray &path)
{
    struct stat info { };
    return ::lstat(path.constData(), &info) == 0 ? int(info.st_nlink) : 0;
}

// The seam's calls for as long as the object lives; the defaults come back after. `rename`
// answers with `renameError` when it is not 0, and counts its calls.
struct Answers {
    setaside::MoveIo saved = setaside::moveIo();
    int renames = 0;
    explicit Answers(int renameError)
    {
        auto real = saved.renameNoReplace;
        setaside::moveIo().renameNoReplace = [this, real, renameError](const char *from,
                                                 const char *to) {
            ++renames;
            if (renameError == 0)
                return real(from, to);
            errno = renameError;
            return -1;
        };
    }
    void link(int error)
    {
        setaside::moveIo().link = [error](const char *, const char *) {
            errno = error;
            return -1;
        };
    }
    // The taking away of `path` is refused with `error`; with `andGone` the name goes first.
    void unlink(const QByteArray &path, int error, bool andGone)
    {
        auto real = saved.unlink;
        setaside::moveIo().unlink = [real, path, error, andGone](const char *name) {
            if (path != QByteArray(name))
                return real(name);
            if (andGone)
                real(name);
            errno = error;
            return -1;
        };
    }
    ~Answers() { setaside::moveIo() = saved; }
};

// The scratch seam's flock answers ENOLCK, as a disk with no locks does.
struct NoLocks {
    std::function<int(int, int)> flock = scratchIo().flock;
    NoLocks()
    {
        scratchIo().flock = [](int, int) {
            errno = ENOLCK;
            return -1;
        };
    }
    ~NoLocks() { scratchIo().flock = flock; }
};

}

class LibraryPutBackFallbackTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void withNoNoReplaceRenameASecondNameGivesTheNameBack();
    void aTakenNameOnTheSecondNamePathKeepsTheFile();
    void aFirstNameThatCannotBeTakenAwayTakesTheSecondBack();
    void aFirstNameGoneAfterARefusalIsPutBack();
    void aDiskWithNoSecondNamesIsSaid();
    void aReadOnlyDiskIsSaid();
    void twoNamesThatReadAlikeArePutBackAsTwo();
    void twoNamesThatReadAlikeAreKeptAsTwo();
    void twoNamesThatReadAlikeAreNotPutBackAsTwo();
    void twoNamesThatReadAlikeAreUncheckedAsTwo();
    void aRefusedStoreStillSaysWhatWasNotPutBack();

private:
    ScanReport scan() { return m_library->scan({ m_music }, options()); }
    QByteArray waiting(const QByteArray &name) const
    {
        return m_bytes + "/.linuxbee-replaced-1/" + name;
    }
    QByteArray real(const QByteArray &name) const { return m_bytes + '/' + name; }

    QTemporaryDir m_dir;
    int m_round = 0;
    QString m_roundPath;
    QString m_music;
    QByteArray m_bytes; // the music folder's path, as bytes
    std::unique_ptr<Library> m_library;
};

void LibraryPutBackFallbackTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    QVERIFY(m_dir.isValid());
    m_roundPath = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round); // a folder of each row's own
    m_music = m_roundPath + QStringLiteral("/music");
    m_bytes = QFile::encodeName(m_music);
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/.linuxbee-replaced-1")));
    m_library = Library::open(m_roundPath + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void LibraryPutBackFallbackTest::cleanup()
{
    m_library.reset();
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void LibraryPutBackFallbackTest::withNoNoReplaceRenameASecondNameGivesTheNameBack()
{
    // R4: the disk answers EINVAL to the never-replacing rename; the second name is used.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    ScanReport r;
    {
        const Answers seam(EINVAL);
        r = scan();
        QVERIFY2(seam.renames == 1, "the put-back's rename goes through setaside::moveIo()");
    }
    QCOMPARE(r.setAsidePutBack, QStringList({ QFile::decodeName(real("a.mp3")) }));
    QCOMPARE(r.setAsideNotPutBack.size(), 0);
    QCOMPARE(bytesAt(real("a.mp3")), QByteArray("the old a"));
    QVERIFY(!there(waiting("a.mp3")));
    QCOMPARE(names(real("a.mp3")), 1);
}

void LibraryPutBackFallbackTest::aTakenNameOnTheSecondNamePathKeepsTheFile()
{
    // R2: the second name is made before the first is taken away. Made after, the file was lost
    // here: the first name gone, and the second refused because the name is taken.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    QVERIFY(makeFile(real("a.mp3"), "the new a"));
    ScanReport r;
    {
        const Answers seam(EINVAL);
        r = scan();
        QCOMPARE(seam.renames, 1);
    }
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideKept, QStringList({ QFile::decodeName(waiting("a.mp3")) }));
    QCOMPARE(bytesAt(waiting("a.mp3")), QByteArray("the old a"));
    QCOMPARE(bytesAt(real("a.mp3")), QByteArray("the new a"));
}

void LibraryPutBackFallbackTest::aFirstNameThatCannotBeTakenAwayTakesTheSecondBack()
{
    // R3: the first name cannot be taken away (EPERM): the second is taken back, so the file has
    // one name, where it waits, and the refusal is said.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    ScanReport r;
    {
        Answers seam(EINVAL);
        seam.unlink(waiting("a.mp3"), EPERM, false);
        r = scan();
        QCOMPARE(seam.renames, 1);
    }
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().waiting, QFile::decodeName(waiting("a.mp3")));
    QCOMPARE(r.setAsideNotPutBack.first().why, QStringLiteral("the folder could not be written"));
    QCOMPARE(bytesAt(waiting("a.mp3")), QByteArray("the old a"));
    QVERIFY(!there(real("a.mp3")));
    QCOMPARE(names(waiting("a.mp3")), 1);
}

void LibraryPutBackFallbackTest::aFirstNameGoneAfterARefusalIsPutBack()
{
    // Item 5: the taking away answers an error, but the first name is gone by then: the file is
    // at its name, and is put back, not said as refused.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    ScanReport r;
    {
        Answers seam(EINVAL);
        seam.unlink(waiting("a.mp3"), EIO, true);
        r = scan();
        QCOMPARE(seam.renames, 1);
    }
    QCOMPARE(r.setAsidePutBack, QStringList({ QFile::decodeName(real("a.mp3")) }));
    QCOMPARE(r.setAsideNotPutBack.size(), 0);
    QCOMPARE(bytesAt(real("a.mp3")), QByteArray("the old a"));
    QVERIFY(!there(waiting("a.mp3")));
    QCOMPARE(names(real("a.mp3")), 1);
}

void LibraryPutBackFallbackTest::aDiskWithNoSecondNamesIsSaid()
{
    // Item 5: a second name refused with EPERM is a disk without them, not a folder that cannot
    // be written.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    ScanReport r;
    {
        Answers seam(EINVAL);
        seam.link(EPERM);
        r = scan();
        QCOMPARE(seam.renames, 1);
    }
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().why,
        QStringLiteral("the disk cannot give a file a second name"));
    QCOMPARE(bytesAt(waiting("a.mp3")), QByteArray("the old a"));
    QVERIFY(!there(real("a.mp3")));
}

void LibraryPutBackFallbackTest::aReadOnlyDiskIsSaid()
{
    // R5: EROFS has words of its own.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    ScanReport r;
    {
        const Answers seam(EROFS);
        r = scan();
        QCOMPARE(seam.renames, 1);
    }
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().why, QStringLiteral("the disk is read-only"));
    QCOMPARE(bytesAt(waiting("a.mp3")), QByteArray("the old a"));
}

void LibraryPutBackFallbackTest::twoNamesThatReadAlikeArePutBackAsTwo()
{
    // Item 2: `caf\xe9` and `caf\xe8` are not UTF-8 and read alike as text; they are two files.
    QVERIFY(makeFile(waiting("caf\xe9.mp3"), "e9"));
    QVERIFY(makeFile(waiting("caf\xe8.mp3"), "e8"));
    const ScanReport r = scan();
    QCOMPARE(r.setAsidePutBack.size(), 2);
    QCOMPARE(bytesAt(real("caf\xe9.mp3")), QByteArray("e9"));
    QCOMPARE(bytesAt(real("caf\xe8.mp3")), QByteArray("e8"));
}

void LibraryPutBackFallbackTest::twoNamesThatReadAlikeAreKeptAsTwo()
{
    QVERIFY(makeFile(waiting("caf\xe9.mp3"), "old e9"));
    QVERIFY(makeFile(waiting("caf\xe8.mp3"), "old e8"));
    QVERIFY(makeFile(real("caf\xe9.mp3"), "new e9"));
    QVERIFY(makeFile(real("caf\xe8.mp3"), "new e8"));
    const ScanReport r = scan();
    QCOMPARE(r.setAsideKept.size(), 2);
    QCOMPARE(bytesAt(waiting("caf\xe9.mp3")), QByteArray("old e9"));
    QCOMPARE(bytesAt(waiting("caf\xe8.mp3")), QByteArray("old e8"));
}

void LibraryPutBackFallbackTest::twoNamesThatReadAlikeAreNotPutBackAsTwo()
{
    QVERIFY(makeFile(waiting("caf\xe9.mp3"), "e9"));
    QVERIFY(makeFile(waiting("caf\xe8.mp3"), "e8"));
    ScanReport r;
    {
        const Answers seam(EROFS);
        r = scan();
        QCOMPARE(seam.renames, 2);
    }
    QCOMPARE(r.setAsideNotPutBack.size(), 2);
    QCOMPARE(bytesAt(waiting("caf\xe9.mp3")), QByteArray("e9"));
    QCOMPARE(bytesAt(waiting("caf\xe8.mp3")), QByteArray("e8"));
}

void LibraryPutBackFallbackTest::twoNamesThatReadAlikeAreUncheckedAsTwo()
{
    QVERIFY(makeFile(waiting("caf\xe9.mp3"), "e9"));
    QVERIFY(makeFile(waiting("caf\xe8.mp3"), "e8"));
    ScanReport r;
    {
        const NoLocks seam;
        r = scan();
    }
    QCOMPARE(r.setAsideUnchecked.size(), 2);
    QCOMPARE(bytesAt(waiting("caf\xe9.mp3")), QByteArray("e9"));
    QCOMPARE(bytesAt(waiting("caf\xe8.mp3")), QByteArray("e8"));
}

void LibraryPutBackFallbackTest::aRefusedStoreStillSaysWhatWasNotPutBack()
{
    // R6: the storing is refused (another program holds the library for writing); the file the
    // sweep could not put back is still said, as the ones it moved are (N4 of H1's review).
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    m_library->setWriteWait(std::chrono::milliseconds(50)); // L-WAIT: not the five seconds
    ScanReport r;
    {
        QSqlDatabase holder
            = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("holder"));
        holder.setDatabaseName(m_roundPath + QStringLiteral("/library.db"));
        QVERIFY(holder.open());
        QSqlQuery hold(holder);
        QVERIFY(hold.exec(QStringLiteral("BEGIN IMMEDIATE")));
        {
            const Answers seam(EROFS);
            r = scan();
        }
        QVERIFY(hold.exec(QStringLiteral("ROLLBACK")));
        hold.finish();
        holder.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("holder"));
    QVERIFY2(!r.refused.isEmpty(), "the storing was refused");
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().waiting, QFile::decodeName(waiting("a.mp3")));
    QCOMPARE(r.setAsideNotPutBack.first().why, QStringLiteral("the disk is read-only"));
}

QTEST_GUILESS_MAIN(LibraryPutBackFallbackTest)
#include "tst_library_putback_fallback.moc"
