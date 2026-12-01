// LOCKED ACCEPTANCE TEST (the half-made copies and spares an opening could not check are said; the
// gaps the review of fix-h2a2c named; fix-h2a2f). Written by the reviewer, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-OPEN-LEFTOVERS), playlists.md (Y-LEFTOVERS) and
// tag-safe-save.md (NM-SCRATCH-HOLD, NM-SCRATCH-IO). The review of fix-h2a2c, needs-planner 1: on
// a disk with no locks (NFS, ENOLCK) both sweeps passed a copy or spare over without a word, so
// whole-library copies could pile up unseen; fix-h2a2a's rule is that what could not be checked
// is said, and only a file somebody holds (EWOULDBLOCK) is not. Needs-planner 2: three rows
// nothing locked. `scratchIo().flock` answers ENOLCK where a row says. LINUXBEE_LEFTOVER_AGE is 0.
// Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>

#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"
#include "playlists/playliststore.h"

using namespace linuxbee;

namespace {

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

// The seam's flock for as long as the object lives; the default comes back after.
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

class LibraryOpenUncheckedTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aCopyOnADiskWithNoLocksIsSaid();
    void aLoneJournalOnADiskWithNoLocksIsSaid();
    void aCopyThatCannotBeOpenedIsSaid();
    void aCopySomebodyHoldsIsNotSaid();
    void aDecoyOfTheRightLengthStays();
    void aHeldJournalBesideAFreeCopy();
    void aLibraryInMemorySweepsNothing();
    void aSpareOnADiskWithNoLocksIsSaid();
    void aSpareSomebodyHoldsIsNotSaid();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_folder;
    QString m_db;
    int m_round = 0;
};

void LibraryOpenUncheckedTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_folder = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/r%1").arg(++m_round);
    QVERIFY(QDir().mkpath(m_folder));
    m_db = m_folder + QStringLiteral("/library.db");
    QVERIFY(Library::open(m_db)); // made now, so that each row opens a library that is there
}

void LibraryOpenUncheckedTest::cleanup()
{
    QFile::setPermissions(m_folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    for (const QString &name : QDir(m_folder).entryList(QDir::Files | QDir::Hidden))
        QFile::setPermissions(
            m_folder + QLatin1Char('/') + name, QFile::ReadOwner | QFile::WriteOwner);
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void LibraryOpenUncheckedTest::aCopyOnADiskWithNoLocksIsSaid()
{
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(copy + QStringLiteral("-journal"), "half"));
    std::unique_ptr<Library> library;
    {
        const NoLocks seam;
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList({ copy }));
    QVERIFY(there(copy));
    QVERIFY(there(copy + QStringLiteral("-journal")));
}

void LibraryOpenUncheckedTest::aLoneJournalOnADiskWithNoLocksIsSaid()
{
    const QString journal = m_folder + QStringLiteral("/.lbcopy-Ab12Cd-journal");
    QVERIFY(put(journal, "half"));
    std::unique_ptr<Library> library;
    {
        const NoLocks seam;
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList({ journal }));
    QVERIFY(there(journal));
}

void LibraryOpenUncheckedTest::aCopyThatCannotBeOpenedIsSaid()
{
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    QVERIFY(QFile::setPermissions(copy, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(copy).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 000 (root?)");
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList({ copy }));
    QVERIFY(there(copy));
}

void LibraryOpenUncheckedTest::aCopySomebodyHoldsIsNotSaid()
{
    // EWOULDBLOCK: another program is making its copy. Left, and not said.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    ScratchHold theirs;
    QVERIFY(theirs.take(copy));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QVERIFY(there(copy));
}

void LibraryOpenUncheckedTest::aDecoyOfTheRightLengthStays()
{
    // Needs-planner 2: 22 bytes, as a copy's journal is, and not the shape of one.
    const QString decoy = m_folder + QStringLiteral("/.lbcopy-AbC123-backup1");
    QCOMPARE(QFile::encodeName(QFileInfo(decoy).fileName()).size(), 22);
    QVERIFY(put(decoy, "the owner's own"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QVERIFY(there(decoy));
}

void LibraryOpenUncheckedTest::aHeldJournalBesideAFreeCopy()
{
    // Needs-planner 2: the copy goes; its journal, which somebody holds, stays and is not said.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    const QString journal = copy + QStringLiteral("-journal");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(journal, "half"));
    ScratchHold theirs;
    QVERIFY(theirs.take(journal));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList({ copy }));
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QVERIFY(!there(copy));
    QVERIFY(there(journal));
}

void LibraryOpenUncheckedTest::aLibraryInMemorySweepsNothing()
{
    // Needs-planner 2: a library in memory has no folder; the working folder is not its folder.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    const QString was = QDir::currentPath();
    QVERIFY(QDir::setCurrent(m_folder));
    const std::unique_ptr<Library> library = Library::open(QStringLiteral(":memory:"));
    QDir::setCurrent(was);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QVERIFY(there(copy));
}

void LibraryOpenUncheckedTest::aSpareOnADiskWithNoLocksIsSaid()
{
    const QString root = m_folder + QStringLiteral("/playlists");
    const QString spare = root + QStringLiteral("/Rock/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(root);
    QStringList unchecked;
    QStringList removed;
    {
        const NoLocks seam;
        removed = store.removeLeftovers(&unchecked);
    }
    QCOMPARE(removed, QStringList());
    QCOMPARE(unchecked, QStringList({ spare }));
    QVERIFY(there(spare));
}

void LibraryOpenUncheckedTest::aSpareSomebodyHoldsIsNotSaid()
{
    const QString root = m_folder + QStringLiteral("/playlists");
    const QString spare = root + QStringLiteral("/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    ScratchHold theirs;
    QVERIFY(theirs.take(spare));
    PlaylistStore store(root);
    QStringList unchecked;
    QCOMPARE(store.removeLeftovers(&unchecked), QStringList());
    QCOMPARE(unchecked, QStringList());
    QVERIFY(there(spare));
}

QTEST_GUILESS_MAIN(LibraryOpenUncheckedTest)
#include "tst_library_open_unchecked.moc"
