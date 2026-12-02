// LOCKED ACCEPTANCE TEST (2g, the locks after the names part: the put-back's take-back touches only
// the file held; a first name that cannot be looked at keeps the refusal and says the second name;
// a journal beside a library copy with a second name stays with it; the trash tidy leaves a record
// with a second name). Written by the planner, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SETASIDE, L-OPEN-LEFTOVERS), delete-files.md (FD-TIDY,
// FD-TIDY-SPARE). The review of fix-2g-names: dropping the identity check before the take-back
// unlinked a user file put at the real name and no locked row failed (X6a); one that said "put back"
// for another program's file there was not caught either (X6b); a first name that could not be
// looked at (any error but ENOENT) left the file at two names without the words (X5); the trash
// tidy removed a `.lbrec-` record that had a second name. The seam `setaside::moveIo()` answers
// where a row says; every other call is the real one. LINUXBEE_LEFTOVER_AGE is 0. Every file is
// made here, by its bytes.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>
#include <memory>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "files/trashtidy.h"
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

// The put-back's calls: no never-replacing rename (EINVAL), so the second-name path runs. The
// defaults come back after.
struct SecondNamePath {
    setaside::MoveIo saved = setaside::moveIo();
    SecondNamePath()
    {
        setaside::moveIo().renameNoReplace = [](const char *, const char *) {
            errno = EINVAL;
            return -1;
        };
    }
    ~SecondNamePath() { setaside::moveIo() = saved; }
};

}

class SweepsIdentityTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void theTakeBackNeverRemovesAnotherFile();
    void anotherFileAtTheNameAfterTheFirstIsGoneIsNotSaid();
    void aFirstNameThatCannotBeLookedAtSaysTheTwoNames();
    void aJournalBesideACopyWithASecondNameStaysWithIt();
    void aTrashSpareRecordWithASecondNameStays();
    void aTrashRecordWithASecondNameStays();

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
    QByteArray m_bytes;
    std::unique_ptr<Library> m_library;
};

void SweepsIdentityTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    QVERIFY(m_dir.isValid());
    m_roundPath = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round);
    m_music = m_roundPath + QStringLiteral("/music");
    m_bytes = QFile::encodeName(m_music);
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/.linuxbee-replaced-1")));
    m_library = Library::open(m_roundPath + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void SweepsIdentityTest::cleanup()
{
    ::chmod((m_bytes + "/.linuxbee-replaced-1").constData(), 0755);
    m_library.reset();
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void SweepsIdentityTest::theTakeBackNeverRemovesAnotherFile()
{
    // X6a: the second name is made; the first cannot be taken away (EPERM), and meanwhile a user's
    // file is renamed onto the real name. The take-back must not remove it: it is not the file held.
    const QByteArray from = waiting("a.mp3");
    const QByteArray to = real("a.mp3");
    const QByteArray users = m_bytes + "/users-new.mp3";
    QVERIFY(makeFile(from, "the old a"));
    ScanReport r;
    {
        const SecondNamePath seam;
        auto realUnlink = seam.saved.unlink;
        setaside::moveIo().unlink = [from, to, users, realUnlink](const char *name) {
            if (QByteArray(name) != from)
                return realUnlink(name);
            if (!makeFile(users, "USER FILE") || ::rename(users.constData(), to.constData()) != 0)
                return -2; // the rig failed; the row's checks below say so
            errno = EPERM;
            return -1;
        };
        r = scan();
    }
    QCOMPARE(bytesAt(to), QByteArray("USER FILE"));
    QCOMPARE(bytesAt(from), QByteArray("the old a"));
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().why, QStringLiteral("the folder could not be written"));
}

void SweepsIdentityTest::anotherFileAtTheNameAfterTheFirstIsGoneIsNotSaid()
{
    // X6b: the first name really goes, the call reports a refusal, and another program's file is
    // at the real name. That file is not the one held: not put back, and not said.
    const QByteArray from = waiting("a.mp3");
    const QByteArray to = real("a.mp3");
    const QByteArray other = m_bytes + "/other-new.mp3";
    QVERIFY(makeFile(from, "the old a"));
    ScanReport r;
    {
        const SecondNamePath seam;
        auto realUnlink = seam.saved.unlink;
        setaside::moveIo().unlink = [from, to, other, realUnlink](const char *name) {
            if (QByteArray(name) != from)
                return realUnlink(name);
            realUnlink(name);
            if (!makeFile(other, "ANOTHER PROGRAM") || ::rename(other.constData(), to.constData()) != 0)
                return -2;
            errno = EPERM;
            return -1;
        };
        r = scan();
    }
    QCOMPARE(bytesAt(to), QByteArray("ANOTHER PROGRAM"));
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 0);
}

void SweepsIdentityTest::aFirstNameThatCannotBeLookedAtSaysTheTwoNames()
{
    // X5: the first name cannot be taken away (EPERM), and then cannot be looked at either (its
    // folder loses its search right: EACCES, not ENOENT). The refusal stands; the second name is
    // the file held, so the file is at two names, and the words say so.
    if (::geteuid() == 0)
        QSKIP("root looks into any folder");
    const QByteArray folder = m_bytes + "/.linuxbee-replaced-1";
    const QByteArray from = waiting("a.mp3");
    const QByteArray to = real("a.mp3");
    QVERIFY(makeFile(from, "the old a"));
    ScanReport r;
    {
        const SecondNamePath seam;
        auto realUnlink = seam.saved.unlink;
        setaside::moveIo().unlink = [from, folder, realUnlink](const char *name) {
            if (QByteArray(name) != from)
                return realUnlink(name);
            ::chmod(folder.constData(), 0);
            errno = EPERM;
            return -1;
        };
        r = scan();
    }
    QVERIFY(::chmod(folder.constData(), 0755) == 0);
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().why,
        QStringLiteral("the folder could not be written; it is at its own name as well"));
    QCOMPARE(bytesAt(to), QByteArray("the old a"));
    QCOMPARE(bytesAt(from), QByteArray("the old a"));
}

void SweepsIdentityTest::aJournalBesideACopyWithASecondNameStaysWithIt()
{
    // L-OPEN-LEFTOVERS: a library copy with a second name is left; its journal (one name) is left
    // with it, and both are said as not checked.
    m_library.reset();
    const QByteArray folder = QFile::encodeName(m_roundPath);
    const QByteArray copy = folder + "/.lbcopy-ABC123";
    const QByteArray journal = copy + "-journal";
    QVERIFY(makeFile(folder + "/kept-by-hand.db", "a copy the user keeps"));
    QVERIFY(::link((folder + "/kept-by-hand.db").constData(), copy.constData()) == 0);
    QVERIFY(makeFile(journal, "journal"));
    m_library = Library::open(m_roundPath + QStringLiteral("/library.db"));
    QVERIFY(m_library);
    QCOMPARE(m_library->leftoversAtOpening(), QStringList());
    QCOMPARE(m_library->leftoversUncheckedAtOpening(),
        QStringList({ QString::fromUtf8(copy), QString::fromUtf8(journal) }));
    QVERIFY(there(copy));
    QVERIFY(there(journal));
}

void SweepsIdentityTest::aTrashSpareRecordWithASecondNameStays()
{
    // FD-TIDY-SPARE: a half-made record with another name too is not removed (that name would go).
    const QString home = m_roundPath + QStringLiteral("/Trash");
    QVERIFY(QDir().mkpath(home + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(home + QStringLiteral("/info")));
    const QByteArray bytes = QFile::encodeName(home);
    QVERIFY(makeFile(bytes + "/kept.txt", "the user's"));
    const QByteArray spare = bytes + "/info/.lbrec-abc123";
    QVERIFY(::link((bytes + "/kept.txt").constData(), spare.constData()) == 0);
    const TrashTidy t = tidyTrashesAt(home, QString());
    QCOMPARE(t.removedSpares, QStringList());
    QVERIFY(there(spare));
}

void SweepsIdentityTest::aTrashRecordWithASecondNameStays()
{
    // FD-TIDY: a record whose file is not there, with another name too, is not removed.
    const QString home = m_roundPath + QStringLiteral("/Trash");
    QVERIFY(QDir().mkpath(home + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(home + QStringLiteral("/info")));
    const QByteArray bytes = QFile::encodeName(home);
    QVERIFY(makeFile(bytes + "/kept.txt", "[Trash Info]\nPath=/x.mp3\n"));
    const QByteArray record = bytes + "/info/x.mp3.trashinfo";
    QVERIFY(::link((bytes + "/kept.txt").constData(), record.constData()) == 0);
    const TrashTidy t = tidyTrashesAt(home, QString());
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(record));
}

QTEST_MAIN(SweepsIdentityTest)
#include "tst_sweeps_identity.moc"
