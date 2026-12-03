// LOCKED ACCEPTANCE TEST (2g-start-rows: rows for what the review of fix-u2b found right in every
// probe and locked by nothing; linuxbeectl says the library's leftovers in the application's words).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-OPEN-LEFTOVERS) and playlists.md (Y-LEFTOVERS). The
// review of fix-u2b, needs-planner 1, mutations not caught:
// - M12, a `-journal` that is a link or a folder beside a copy that could not be checked was not
//   to be listed;
// - M13, a file gone by the time of its removal is not said;
// - M14, a journal whose removal is refused beside a free copy is said;
// - M15, linuxbeectl's not-removed lines;
// - M17, the order of two or more not removed.
// `scratchIo().unlink` and `scratchIo().flock` answer as a row says. LINUXBEE_LEFTOVER_AGE is 0.
// Every file is made here.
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

// The seam's unlink answers with `answer` for as long as the object lives.
struct Unlinking {
    std::function<int(const char *)> unlink = scratchIo().unlink;
    explicit Unlinking(std::function<int(const char *)> answer) { scratchIo().unlink = answer; }
    ~Unlinking() { scratchIo().unlink = unlink; }
};

// Refuses with `error` every name that ends in `ending` ("" for every name).
std::function<int(const char *)> refusing(int error, const QByteArray &ending)
{
    return [error, ending](const char *path) {
        if (!QByteArray(path).endsWith(ending))
            return ::unlink(path);
        errno = error;
        return -1;
    };
}

// Another program removes the file just before linuxBee does: linuxBee is told ENOENT.
int goneFirst(const char *path)
{
    ::unlink(path);
    errno = ENOENT;
    return -1;
}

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

}

class StartLeftoversMoreTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aJournalThatIsNotAFileIsNotListedWithItsUncheckedCopy_data();
    void aJournalThatIsNotAFileIsNotListedWithItsUncheckedCopy();
    void aCopyAndJournalGoneByThenAreNotSaid();
    void aSpareGoneByThenIsNotSaid();
    void aRefusedJournalBesideAFreeCopyIsSaid();
    void theLibrarysNotRemovedComeInOrder();
    void thePlaylistsNotRemovedComeInOrder();
    void linuxbeectlSaysTheLibrarysLeftoversInTheApplicationsWords();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_folder;
    QString m_db;
    QString m_playlists;
    int m_round = 0;
};

void StartLeftoversMoreTest::init()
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

void StartLeftoversMoreTest::cleanup()
{
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void StartLeftoversMoreTest::aJournalThatIsNotAFileIsNotListedWithItsUncheckedCopy_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("a link to a file of the user's") << QStringLiteral("link");
    QTest::newRow("a folder") << QStringLiteral("folder");
}

void StartLeftoversMoreTest::aJournalThatIsNotAFileIsNotListedWithItsUncheckedCopy()
{
    // M12: the journal listed with a copy that could not be checked is a regular file; a link or
    // a folder of that name is not listed, and it, and what it leads to, stay.
    QFETCH(QString, kind);
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    const QString journal = copy + QStringLiteral("-journal");
    const QString users = m_folder + QStringLiteral("/precious.txt");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(users, "precious"));
    if (kind == QLatin1String("link")) {
        QVERIFY(QFile::link(users, journal));
    } else {
        QVERIFY(QDir().mkpath(journal));
        QVERIFY(put(journal + QStringLiteral("/keep"), "keep"));
    }
    std::unique_ptr<Library> library;
    {
        const NoLocks seam;
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList({ copy }));
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(there(copy));
    QVERIFY(there(journal));
    QVERIFY(there(users));
    if (kind == QLatin1String("folder"))
        QVERIFY(there(journal + QStringLiteral("/keep")));
}

void StartLeftoversMoreTest::aCopyAndJournalGoneByThenAreNotSaid()
{
    // M13: a copy, its journal and a lone journal that another program removes first: gone, and
    // not said as removed, unchecked or not removed.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    const QString lone = m_folder + QStringLiteral("/.lbcopy-Lone01-journal");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(copy + QStringLiteral("-journal"), "half"));
    QVERIFY(put(lone, "half"));
    std::unique_ptr<Library> library;
    {
        const Unlinking seam(goneFirst);
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(told(library->leftoversNotRemovedAtOpening()), QString());
    QCOMPARE(library->leftoversUncheckedAtOpening(), QStringList());
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(!there(copy));
    QVERIFY(!there(lone));
}

void StartLeftoversMoreTest::aSpareGoneByThenIsNotSaid()
{
    const QString spare = m_playlists + QStringLiteral("/Rock/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(m_playlists);
    QStringList unchecked;
    QList<NotRemovedFile> refused;
    QStringList removed;
    {
        const Unlinking seam(goneFirst);
        removed = store.removeLeftovers(&unchecked, &refused);
    }
    QCOMPARE(told(refused), QString());
    QCOMPARE(unchecked, QStringList());
    QCOMPARE(removed, QStringList());
    QVERIFY(!there(spare));
}

void StartLeftoversMoreTest::aRefusedJournalBesideAFreeCopyIsSaid()
{
    // M14: the copy is free and old and goes; its journal's removal is refused: it stays, said
    // with the reason.
    const QString copy = m_folder + QStringLiteral("/.lbcopy-Ab12Cd");
    const QString journal = copy + QStringLiteral("-journal");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(journal, "half"));
    std::unique_ptr<Library> library;
    {
        const Unlinking seam(refusing(EACCES, "-journal"));
        library = Library::open(m_db);
    }
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList({ copy }));
    QCOMPARE(told(library->leftoversNotRemovedAtOpening()),
        journal + QStringLiteral(" (the folder could not be written)"));
    QVERIFY(!there(copy));
    QVERIFY(there(journal));
}

void StartLeftoversMoreTest::theLibrarysNotRemovedComeInOrder()
{
    // M17, the library's side: ascending, whatever order the folder lists them in.
    const QString b = m_folder + QStringLiteral("/.lbcopy-Bb22Bb");
    const QString a = m_folder + QStringLiteral("/.lbcopy-Aa11Aa");
    const QString c = m_folder + QStringLiteral("/.lbcopy-Cc33Cc-journal");
    QVERIFY(put(b, "half"));
    QVERIFY(put(c, "half"));
    QVERIFY(put(a, "half"));
    std::unique_ptr<Library> library;
    {
        const Unlinking seam(refusing(EROFS, ""));
        library = Library::open(m_db);
    }
    QVERIFY(library);
    const QString why = QStringLiteral(" (the disk is read-only)");
    QCOMPARE(told(library->leftoversNotRemovedAtOpening()),
        QStringList({ a + why, b + why, c + why }).join(QLatin1Char('|')));
}

void StartLeftoversMoreTest::thePlaylistsNotRemovedComeInOrder()
{
    // M17, the playlists' side.
    const QString z = m_playlists + QStringLiteral("/Rock/.lbsave-zz99zz");
    const QString a = m_playlists + QStringLiteral("/.lbsave-aa11aa");
    const QString j = m_playlists + QStringLiteral("/Jazz/.lbsave-jj55jj");
    QVERIFY(put(z, "half"));
    QVERIFY(put(a, "half"));
    QVERIFY(put(j, "half"));
    PlaylistStore store(m_playlists);
    QStringList unchecked;
    QList<NotRemovedFile> refused;
    {
        const Unlinking seam(refusing(EACCES, ""));
        store.removeLeftovers(&unchecked, &refused);
    }
    const QString why = QStringLiteral(" (the folder could not be written)");
    QCOMPARE(told(refused), QStringList({ a + why, j + why, z + why }).join(QLatin1Char('|')));
}

void StartLeftoversMoreTest::linuxbeectlSaysTheLibrarysLeftoversInTheApplicationsWords()
{
    // M15: linuxbeectl's lines are the library's part of the application's (libraryLeftovers, then
    // startLeftoverLines), not a copy of their words of its own. One of each kind, two not removed.
    const QString removedOne = m_folder + QStringLiteral("/.lbcopy-Rr00Rr");
    const QString refusedA = m_folder + QStringLiteral("/.lbcopy-Aa11Aa");
    const QString refusedB = m_folder + QStringLiteral("/.lbcopy-Bb22Bb-journal");
    QVERIFY(put(removedOne, "half"));
    QVERIFY(put(refusedA, "half"));
    QVERIFY(put(refusedB, "half"));
    std::unique_ptr<Library> library;
    {
        const Unlinking seam([&](const char *path) {
            if (QFile::decodeName(path) == removedOne)
                return ::unlink(path);
            errno = EACCES;
            return -1;
        });
        library = Library::open(m_db);
    }
    QVERIFY(library);
    const StartLeftovers left = libraryLeftovers(*library);
    QCOMPARE(left.removedAmongPlaylists, QStringList());
    QCOMPARE(left.uncheckedAmongPlaylists, QStringList());
    QCOMPARE(told(left.notRemovedAmongPlaylists), QString());
    const QStringList want {
        QStringLiteral("linuxbeectl: removed 1 half-made file linuxBee had left beside the library:"),
        QStringLiteral("  ") + removedOne,
        QStringLiteral("linuxbeectl: could not remove 2 half-made files linuxBee had left beside the "
                       "library, so they are left where they are:"),
        QStringLiteral("  ") + refusedA + QStringLiteral(" (the folder could not be written)"),
        QStringLiteral("  ") + refusedB + QStringLiteral(" (the folder could not be written)"),
    };
    QCOMPARE(startLeftoverLines(left, QStringLiteral("linuxbeectl")), want);
}

QTEST_GUILESS_MAIN(StartLeftoversMoreTest)
#include "tst_start_leftovers_more.moc"
