// LOCKED ACCEPTANCE TEST (a writing open removes the half-made copies of the library linuxBee left;
// the copy before a step is held while it is made; fix-h2a2c). Written by the reviewer, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SCHEMA, L-OPEN-LEFTOVERS, L-READ) and tag-safe-save.md
// (NM-SCRATCH-HOLD, NM-SCRATCH-IO). `.lbcopy-` and six letters or digits is the spare that
// L-SCHEMA's copy is made under (VACUUM INTO, which makes `-journal` beside it while it runs).
// LINUXBEE_LEFTOVER_AGE is 0 except where a row says. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"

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

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArrayLiteral("<cannot open>");
}

// A library as schema 1 had it, with two tracks (as tst_library_copy_before_step makes one).
bool makeOld(const QString &file)
{
    bool ok = false;
    {
        QSqlDatabase db
            = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("old"));
        db.setDatabaseName(file);
        ok = db.open();
        QSqlQuery q(db);
        const QStringList statements {
            QStringLiteral(
                "CREATE TABLE tracks (id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT NOT "
                "NULL UNIQUE, category TEXT NOT NULL, size_bytes INTEGER NOT NULL, "
                "modified_secs INTEGER NOT NULL, date_added_secs INTEGER NOT NULL, "
                "play_count INTEGER NOT NULL DEFAULT 0, skip_count INTEGER NOT NULL "
                "DEFAULT 0, last_played_secs INTEGER NOT NULL DEFAULT (-1), missing "
                "INTEGER NOT NULL DEFAULT 0, picture_count INTEGER NOT NULL DEFAULT 0, "
                "tags_json TEXT NOT NULL)"),
            QStringLiteral("CREATE INDEX tracks_by_category ON tracks (category)"),
            QStringLiteral("INSERT INTO tracks (id, path, category, size_bytes, modified_secs, "
                           "date_added_secs, play_count, tags_json) VALUES (1, '/music/a.flac', "
                           "'Music', 10, 1700000000, 1700000100, 4, '{}')"),
            QStringLiteral("INSERT INTO tracks (id, path, category, size_bytes, modified_secs, "
                           "date_added_secs, play_count, tags_json) VALUES (2, '/music/b.flac', "
                           "'Music', 11, 1700000000, 1700000100, 5, '{}')"),
            QStringLiteral("PRAGMA user_version = 1"),
        };
        for (const QString &statement : statements)
            ok = ok && q.exec(statement);
        q.finish();
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("old"));
    return ok;
}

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

class LibraryOpenLeftoversTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aWritingOpenRemovesThemAndSaysWhich();
    void aReadingOpenRemovesNothing();
    void aCopySomebodyHoldsStaysWithItsJournal();
    void aYoungCopyStays();
    void onlyTheExactShapeIsRemoved();
    void onlyTheLibrarysOwnFolder();
    void aFileRenamedOntoACopyStays();
    void theCopyBeforeAStepIsHeldWhileItIsMade();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_folder;
    QString m_db;
};

void LibraryOpenLeftoversTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_folder = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/lib");
    QVERIFY(QDir().mkpath(m_folder));
    m_db = m_folder + QStringLiteral("/library.db");
}

void LibraryOpenLeftoversTest::cleanup()
{
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void LibraryOpenLeftoversTest::aWritingOpenRemovesThemAndSaysWhich()
{
    // A copy with its journal (a kill during VACUUM INTO), and a journal alone.
    QVERIFY(Library::open(m_db));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-AbC123"), "half"));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-AbC123-journal"), "half"));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-Zz9Zz9-journal"), "half"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(),
        QStringList({ m_folder + QStringLiteral("/.lbcopy-AbC123"),
            m_folder + QStringLiteral("/.lbcopy-AbC123-journal"),
            m_folder + QStringLiteral("/.lbcopy-Zz9Zz9-journal") }));
    QVERIFY(!there(m_folder + QStringLiteral("/.lbcopy-AbC123")));
    QVERIFY(!there(m_folder + QStringLiteral("/.lbcopy-AbC123-journal")));
    QVERIFY(!there(m_folder + QStringLiteral("/.lbcopy-Zz9Zz9-journal")));
    QVERIFY(!library->readCount().failed());
}

void LibraryOpenLeftoversTest::aReadingOpenRemovesNothing()
{
    // L-READ (RO-1): an open to read changes nothing on the disk.
    QVERIFY(Library::open(m_db));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-AbC123"), "half"));
    const std::unique_ptr<Library> library = Library::openToRead(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(there(m_folder + QStringLiteral("/.lbcopy-AbC123")));
}

void LibraryOpenLeftoversTest::aCopySomebodyHoldsStaysWithItsJournal()
{
    // Another linuxBee making its copy holds it: neither the copy nor its journal goes.
    QVERIFY(Library::open(m_db));
    const QString copy = m_folder + QStringLiteral("/.lbcopy-AbC123");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(copy + QStringLiteral("-journal"), "half"));
    const Held hold(copy);
    QVERIFY(hold.fd >= 0);
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(there(copy));
    QVERIFY(there(copy + QStringLiteral("-journal")));
}

void LibraryOpenLeftoversTest::aYoungCopyStays()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    QVERIFY(Library::open(m_db));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-AbC123"), "half"));
    QVERIFY(put(m_folder + QStringLiteral("/.lbcopy-Zz9Zz9-journal"), "half"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(there(m_folder + QStringLiteral("/.lbcopy-AbC123")));
    QVERIFY(there(m_folder + QStringLiteral("/.lbcopy-Zz9Zz9-journal")));
}

void LibraryOpenLeftoversTest::onlyTheExactShapeIsRemoved()
{
    QVERIFY(Library::open(m_db));
    const QStringList kept = { QStringLiteral(".lbcopy-AbC12"), QStringLiteral(".lbcopy-AbC1234"),
        QStringLiteral(".lbcopy-AbC_23"), QStringLiteral(".lbcopy-AbC123-wal"),
        QStringLiteral(".lbcopy-AbC123-journal2"), QStringLiteral("x.lbcopy-AbC123"),
        QStringLiteral("library.db.schema-1") };
    for (const QString &name : kept)
        QVERIFY(put(m_folder + QLatin1Char('/') + name, "keep"));
    const QString outside = m_dir->path() + QStringLiteral("/outside");
    QVERIFY(put(outside, "not ours"));
    QVERIFY(::symlink(QFile::encodeName(outside).constData(),
                QFile::encodeName(m_folder + QStringLiteral("/.lbcopy-L1nk00")).constData())
        == 0);
    QVERIFY(QDir().mkpath(m_folder + QStringLiteral("/.lbcopy-F0ld3r")));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    for (const QString &name : kept)
        QVERIFY2(there(m_folder + QLatin1Char('/') + name), qPrintable(name));
    QVERIFY(there(m_folder + QStringLiteral("/.lbcopy-L1nk00")));
    QVERIFY(there(m_folder + QStringLiteral("/.lbcopy-F0ld3r")));
    QCOMPARE(bytesOf(outside), QByteArray("not ours"));
}

void LibraryOpenLeftoversTest::onlyTheLibrarysOwnFolder()
{
    QVERIFY(Library::open(m_db));
    const QString below = m_folder + QStringLiteral("/sub/.lbcopy-AbC123");
    const QString beside = m_dir->path() + QStringLiteral("/.lbcopy-AbC123");
    QVERIFY(put(below, "half"));
    QVERIFY(put(beside, "half"));
    const std::unique_ptr<Library> library = Library::open(m_db);
    QVERIFY(library);
    QCOMPARE(library->leftoversAtOpening(), QStringList());
    QVERIFY(there(below));
    QVERIFY(there(beside));
}

void LibraryOpenLeftoversTest::aFileRenamedOntoACopyStays()
{
    // NM-SCRATCH-HOLD: a file another program renames onto the name after the open took the copy
    // in hand is not removed (ScratchIo's flock is where it is played).
    QVERIFY(Library::open(m_db));
    const QString copy = m_folder + QStringLiteral("/.lbcopy-AbC123");
    const QString theirs = m_folder + QStringLiteral("/theirs.tmp");
    QVERIFY(put(copy, "half"));
    QVERIFY(put(theirs, "another program's"));
    const std::function<int(int, int)> saved = scratchIo().flock;
    bool swapped = false;
    scratchIo().flock = [&](int fd, int operation) {
        if (!swapped && (operation & LOCK_EX))
            swapped = ::rename(QFile::encodeName(theirs).constData(),
                          QFile::encodeName(copy).constData())
                == 0;
        return ::flock(fd, operation);
    };
    std::unique_ptr<Library> library = Library::open(m_db);
    scratchIo().flock = saved;
    QVERIFY(library);
    QVERIFY2(swapped, "the open never asked to hold the copy");
    QCOMPARE(bytesOf(copy), QByteArray("another program's"));
    QCOMPARE(library->leftoversAtOpening(), QStringList());
}

void LibraryOpenLeftoversTest::theCopyBeforeAStepIsHeldWhileItIsMade()
{
    // L-SCHEMA: the spare is held from its making (NM-SCRATCH-HOLD); it is the file that gets the
    // copy's name.
    QVERIFY(makeOld(m_db));
    QList<ino_t> asked;
    const std::function<int(int, int)> saved = scratchIo().flock;
    scratchIo().flock = [&](int fd, int operation) {
        struct stat info { };
        if ((operation & LOCK_EX) && ::fstat(fd, &info) == 0)
            asked.append(info.st_ino);
        return ::flock(fd, operation);
    };
    std::unique_ptr<Library> library = Library::open(m_db);
    scratchIo().flock = saved;
    QVERIFY(library);
    const QString copy = library->stepAtOpening().copyPath;
    QCOMPARE(copy, m_db + QStringLiteral(".schema-1"));
    struct stat info { };
    QVERIFY(::stat(QFile::encodeName(copy).constData(), &info) == 0);
    QVERIFY2(asked.contains(info.st_ino), "the copy was not held while it was made");
    QCOMPARE(library->leftoversAtOpening(), QStringList());
}

QTEST_GUILESS_MAIN(LibraryOpenLeftoversTest)
#include "tst_library_open_leftovers.moc"
