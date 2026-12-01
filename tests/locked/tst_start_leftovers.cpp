// LOCKED ACCEPTANCE TEST (a half-made file whose removal is refused is said, with the reason; the
// start's counts and lines are made in core; the rows nothing locked; fix-u2b). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-OPEN-LEFTOVERS) and playlists.md (Y-LEFTOVERS). The
// review of fix-h2a2f, item 1: a leftover that was checked, free and old, but whose removal was
// refused (a playlist folder of mode 0555) was said at no start, every start. Item 4: R5 (the age
// is asked first), R10 (an unchecked journal beside a free copy is said) and R6 (the application
// passed 0 for a count) were locked by no row; the start's lists, its line and its lines for
// standard error are now made in core (`library/startleftovers.h`), which the application calls.
// `scratchIo().unlink` refuses where a row says; `scratchIo().flock` answers ENOLCK where a row
// says. LINUXBEE_LEFTOVER_AGE is 0 unless a row says. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>
#include <functional>

#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"
#include "library/startleftovers.h"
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

// The seam's unlink refuses every name with `error` for as long as the object lives.
struct NoRemoving {
    std::function<int(const char *)> unlink = scratchIo().unlink;
    explicit NoRemoving(int error)
    {
        scratchIo().unlink = [error](const char *) {
            errno = error;
            return -1;
        };
    }
    ~NoRemoving() { scratchIo().unlink = unlink; }
};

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

QString told(const QList<NotRemovedFile> &files)
{
    QStringList out;
    for (const NotRemovedFile &one : files)
        out << one.path + QStringLiteral(" (") + one.why + QLatin1Char(')');
    return out.join(QLatin1Char('|'));
}

NotRemovedFile notRemoved(const QString &path, const QString &why)
{
    NotRemovedFile one;
    one.path = path;
    one.why = why;
    return one;
}

}

class StartLeftoversTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aSpareWhoseRemovalIsRefusedIsSaid();
    void aCopyWhoseRemovalIsRefusedIsSaid();
    void aYoungCopyThatCannotBeOpenedIsNotSaid();
    void anUncheckedJournalBesideAFreeCopyIsSaid();
    void theStartCountsWhatWasNotChecked();
    void theStartCountsWhatWasNotRemoved();
    void theStartLineSaysWhatWasNotRemoved();
    void theLinesForStandardErrorSayWhatWasNotRemoved();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_folder;
    QString m_db;
    QString m_playlists;
    int m_round = 0;
};

void StartLeftoversTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_folder = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/r%1").arg(++m_round);
    QVERIFY(QDir().mkpath(m_folder));
    m_db = m_folder + QStringLiteral("/library.db");
    m_playlists = m_folder + QStringLiteral("/playlists");
    QVERIFY(QDir().mkpath(m_playlists));
    QVERIFY(Library::open(m_db)); // made now, so that each row opens a library that is there
}

void StartLeftoversTest::cleanup()
{
    for (const QString &name : QDir(m_folder).entryList(QDir::Files | QDir::Hidden))
        QFile::setPermissions(
            m_folder + QLatin1Char('/') + name, QFile::ReadOwner | QFile::WriteOwner);
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void StartLeftoversTest::aSpareWhoseRemovalIsRefusedIsSaid()
{
    // Item 1: free and old, but the folder refuses the removal (EACCES): said, with the reason.
    const QString spare = m_playlists + QStringLiteral("/Rock/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(m_playlists);
    QStringList unchecked;
    QList<NotRemovedFile> refused;
    QStringList removed;
    {
        const NoRemoving seam(EACCES);
        removed = store.removeLeftovers(&unchecked, &refused);
    }
    QCOMPARE(removed, QStringList());
    QCOMPARE(unchecked, QStringList());
    QCOMPARE(told(refused), spare + QStringLiteral(" (the folder could not be written)"));
    QVERIFY(there(spare));
}

void StartLeftoversTest::aCopyWhoseRemovalIsRefusedIsSaid()
{
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    std::unique_ptr<Library> library;
    {
        const NoRemoving seam(EROFS);
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QCOMPARE(told(library->leftoversNotRemovedAtOpening()),
        copy + QStringLiteral(" (the disk is read-only)"));
    QVERIFY(there(copy));
}

void StartLeftoversTest::aYoungCopyThatCannotBeOpenedIsNotSaid()
{
    // R5: the age is asked first, of the entry itself, so a young copy is passed over before it
    // is opened; one that cannot be opened is not said while it is young.
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    QVERIFY(QFile::setPermissions(copy, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(copy).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 0000 (root?)");
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QVERIFY(there(copy));
}

void StartLeftoversTest::anUncheckedJournalBesideAFreeCopyIsSaid()
{
    // R10 (choice 2 of fix-h2a2f): the copy goes; its journal, which cannot be opened, stays and
    // is said.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    const QString journal = copy + QStringLiteral("-journal");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(journal, "half"));
    QVERIFY(QFile::setPermissions(journal, QFileDevice::Permissions()));
    if (::access(QFile::encodeName(journal).constData(), R_OK) == 0)
        QSKIP("this user can read a file of mode 0000 (root?)");
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList({ copy }));
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList({ journal }));
    QVERIFY(!there(copy));
    QVERIFY(there(journal));
}

void StartLeftoversTest::theStartCountsWhatWasNotChecked()
{
    // R6: the library's copy is removed at the opening; the playlists' spare cannot be checked.
    // The start line counts both, as the application shows it.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    const QString spare = m_playlists + QStringLiteral("/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(m_playlists);
    StartLeftovers left;
    {
        const NoLocks seam;
        left = sweepAtStart(*library, store);
    }
    QCOMPARE(left.removedBesideLibrary, QStringList({ copy }));
    QCOMPARE(left.uncheckedAmongPlaylists, QStringList({ spare }));
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("Removed 1 half-made file linuxBee had left; 1 more was not checked (left "
                       "where it is)"));
}

void StartLeftoversTest::theStartCountsWhatWasNotRemoved()
{
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    QVERIFY(put(copy, "half"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    const QString spare = m_playlists + QStringLiteral("/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(m_playlists);
    StartLeftovers left;
    {
        const NoRemoving seam(EACCES);
        left = sweepAtStart(*library, store);
    }
    QCOMPARE(left.removedBesideLibrary, QStringList({ copy }));
    QCOMPARE(told(left.notRemovedAmongPlaylists),
        spare + QStringLiteral(" (the folder could not be written)"));
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("Removed 1 half-made file linuxBee had left; 1 more could not be removed "
                       "(left where it is)"));
}

void StartLeftoversTest::theStartLineSaysWhatWasNotRemoved()
{
    StartLeftovers left;
    left.notRemovedAmongPlaylists << notRemoved(QStringLiteral("/p/a"), QStringLiteral("x"));
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("1 half-made file linuxBee had left could not be removed (left where it "
                       "is)"));
    left.notRemovedBesideLibrary << notRemoved(QStringLiteral("/p/b"), QStringLiteral("x"));
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("2 half-made files linuxBee had left could not be removed (left where they "
                       "are)"));
    left.uncheckedBesideLibrary << QStringLiteral("/p/c");
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("1 half-made file linuxBee had left was not checked (left where it is); 2 "
                       "more could not be removed (left where they are)"));
    left.removedAmongPlaylists << QStringLiteral("/p/d");
    QCOMPARE(startLine(SchemaStep(), left),
        QStringLiteral("Removed 1 half-made file linuxBee had left; 1 more was not checked (left "
                       "where it is); 2 more could not be removed (left where they are)"));
}

void StartLeftoversTest::theLinesForStandardErrorSayWhatWasNotRemoved()
{
    StartLeftovers left;
    left.removedBesideLibrary << QStringLiteral("/p/a");
    left.uncheckedAmongPlaylists << QStringLiteral("/p/b");
    left.notRemovedBesideLibrary << notRemoved(QStringLiteral("/p/c"),
        QStringLiteral("the disk is read-only"));
    left.notRemovedAmongPlaylists
        << notRemoved(QStringLiteral("/p/d"), QStringLiteral("the folder could not be written"))
        << notRemoved(QStringLiteral("/p/e"), QStringLiteral("the folder could not be written"));
    const QStringList want {
        QStringLiteral("linuxbee: removed 1 half-made file linuxBee had left beside the library:"),
        QStringLiteral("  /p/a"),
        QStringLiteral("linuxbee: could not check 1 half-made file linuxBee had left among the "
                       "playlists, so it is left where it is:"),
        QStringLiteral("  /p/b"),
        QStringLiteral("linuxbee: could not remove 1 half-made file linuxBee had left beside the "
                       "library, so it is left where it is:"),
        QStringLiteral("  /p/c (the disk is read-only)"),
        QStringLiteral("linuxbee: could not remove 2 half-made files linuxBee had left among the "
                       "playlists, so they are left where they are:"),
        QStringLiteral("  /p/d (the folder could not be written)"),
        QStringLiteral("  /p/e (the folder could not be written)"),
    };
    QCOMPARE(startLeftoverLines(left, QStringLiteral("linuxbee")), want);
}

QTEST_GUILESS_MAIN(StartLeftoversTest)
#include "tst_start_leftovers.moc"
