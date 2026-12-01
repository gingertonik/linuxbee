// LOCKED ACCEPTANCE TEST (a scan removes the half-made files linuxBee left, never one somebody
// holds; fix-h2a1). Written by the reviewer, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/library.md (L-LEFTOVERS, L-SETASIDE) and folder-monitor.md
// (FM-LIBRARY). A killed conversion, tag save or Organise copy leaves a hidden scratch file
// (`.lbpart-`, `.lbsave-`, `.lbmove-`) in a music folder that nothing looked at again. A scan
// somebody asked for removes it when it has exactly our shape, is a regular file, nobody holds it
// and its last change is more than the age ago. What is said is checked by
// cli_library_scan_leftovers.sh and tst_ui_libraryshell_scan_leftovers; this test looks at the
// disk. LINUXBEE_LEFTOVER_AGE is 0 here, so a file just made counts as old, except in the rows
// that check the age. `flock` locks belong to an open file description, so this test's own open
// plays the other program. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "library/foldermonitor.h"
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

bool music(const QString &path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    return QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), path);
}

// Whether anything is at the path, a link that leads nowhere included.
bool there(const QString &path)
{
    struct stat info { };
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
}

// The test's own hold on a file, as another program's.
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

class LibraryScanLeftoversTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void oldFreeLeftoversGo();
    void onlyOurExactShapes();
    void aHeldLeftoverStays();
    void aYoungLeftoverStays();
    void anOldModificationTimeIsNotAge();
    void aLinkIsNotFollowed();
    void notInHiddenFoldersNorOutsideTheFolders();
    void aHeldSetAsideFileIsLeftAndNotSaid();
    void theMonitorsScannerDoesNotSweep();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_music;
    std::unique_ptr<Library> m_library;
};

void LibraryScanLeftoversTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_music = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/music");
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/a")));
    QVERIFY(music(m_music + QStringLiteral("/a/song.flac")));
    m_library = Library::open(m_dir->path() + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void LibraryScanLeftoversTest::cleanup()
{
    m_library.reset();
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void LibraryScanLeftoversTest::oldFreeLeftoversGo()
{
    // The three shapes, at the top and in a folder below: each goes. The music stays and is found.
    const QStringList ours { m_music + QStringLiteral("/.lbpart-abc123-x.mp3"),
        m_music + QStringLiteral("/a/.lbsave-k3x9qa-song.flac"),
        m_music + QStringLiteral("/a/.lbmove-q1w2e3"),
        m_music + QStringLiteral("/a/.lbpart-zz99zz-a name [1] with ~ more.ogg") };
    for (const QString &path : ours)
        QVERIFY(put(path, "half"));
    const ScanReport r = m_library->scan({ m_music }, options());
    QVERIFY(r.refused.isEmpty());
    for (const QString &path : ours)
        QVERIFY2(!there(path), qPrintable(path));
    QCOMPARE(r.added.size(), 1);
    QVERIFY(QFileInfo::exists(m_music + QStringLiteral("/a/song.flac")));
}

void LibraryScanLeftoversTest::onlyOurExactShapes()
{
    // A name that is not exactly one of ours is the owner's, whatever it looks like.
    const QStringList stay { QStringLiteral(".lbpart-ABC123-x.mp3"),
        QStringLiteral(".lbpart-abc12-x.mp3"), QStringLiteral(".lbpart-abc123x.mp3"),
        QStringLiteral(".lbpart-abc123-"), QStringLiteral("lbpart-abc123-x.mp3"),
        QStringLiteral("x.lbpart-abc123-y.mp3"), QStringLiteral(".lbsave-abc123"),
        QStringLiteral(".lbsave-ab_123-x.mp3"), QStringLiteral(".lbmove-abc1234"),
        QStringLiteral(".lbmove-abc12"), QStringLiteral(".lbmove-ABC123"),
        QStringLiteral(".lbmove-abc123-x.mp3"), QStringLiteral(".lbcopy-abc123"),
        QStringLiteral(".lbrec-abc123") };
    for (const QString &name : stay)
        QVERIFY(put(m_music + QStringLiteral("/a/") + name, "the owner's"));
    // A folder of our shape is not a scratch file (only regular files are), and being hidden it is
    // not gone into.
    QVERIFY(put(m_music + QStringLiteral("/a/.lbmove-d0d0d0/keep.txt"), "the owner's"));
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    for (const QString &name : stay)
        QCOMPARE(bytesOf(m_music + QStringLiteral("/a/") + name), QByteArray("the owner's"));
    QCOMPARE(
        bytesOf(m_music + QStringLiteral("/a/.lbmove-d0d0d0/keep.txt")), QByteArray("the owner's"));
}

void LibraryScanLeftoversTest::aHeldLeftoverStays()
{
    // Somebody holds it: a conversion, a save or an Organise at work, whatever its age.
    const QString held = m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3");
    const QString free = m_music + QStringLiteral("/a/.lbmove-abc123");
    QVERIFY(put(held, "at work"));
    QVERIFY(put(free, "half"));
    const Held hold(held);
    QVERIFY(hold.fd >= 0);
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    QCOMPARE(bytesOf(held), QByteArray("at work"));
    QVERIFY(!there(free));
}

void LibraryScanLeftoversTest::aYoungLeftoverStays()
{
    // The age (600 seconds when nothing else is named): a file made just now stays.
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
    const QString young = m_music + QStringLiteral("/a/.lbsave-abc123-song.flac");
    QVERIFY(put(young, "half"));
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    QCOMPARE(bytesOf(young), QByteArray("half"));
}

void LibraryScanLeftoversTest::anOldModificationTimeIsNotAge()
{
    // A copy takes its source's modification time (O-SPARE; a tag save that keeps the time), so
    // the age is the last change of the file itself, not the modification time it was given.
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    const QString given = m_music + QStringLiteral("/a/.lbmove-abc123");
    QVERIFY(put(given, "half"));
    const struct timeval old[2] = { { 1000000000, 0 }, { 1000000000, 0 } };
    QCOMPARE(::utimes(QFile::encodeName(given).constData(), old), 0);
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    QCOMPARE(bytesOf(given), QByteArray("half"));
}

void LibraryScanLeftoversTest::aLinkIsNotFollowed()
{
    // A link of our shape is not ours to remove, nor is what it leads to; one that leads nowhere
    // stays too.
    const QString elsewhere = m_dir->path() + QStringLiteral("/elsewhere.mp3");
    QVERIFY(put(elsewhere, "the owner's"));
    const QString link = m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3");
    const QString dangling = m_music + QStringLiteral("/a/.lbmove-abc123");
    QVERIFY(QFile::link(elsewhere, link));
    QVERIFY(QFile::link(m_dir->path() + QStringLiteral("/nowhere"), dangling));
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    QVERIFY(QFileInfo(link).isSymLink());
    QVERIFY(QFileInfo(dangling).isSymLink());
    QCOMPARE(bytesOf(elsewhere), QByteArray("the owner's"));
}

void LibraryScanLeftoversTest::notInHiddenFoldersNorOutsideTheFolders()
{
    // The walk of L-SETASIDE: below the folders given, never into a hidden folder, never through a
    // linked folder.
    const QString hidden = m_music + QStringLiteral("/.hidden/.lbpart-abc123-x.mp3");
    const QString outside = m_dir->path() + QStringLiteral("/other/.lbpart-abc123-x.mp3");
    QVERIFY(put(hidden, "half"));
    QVERIFY(put(outside, "half"));
    QVERIFY(QFile::link(m_dir->path() + QStringLiteral("/other"), m_music + QStringLiteral("/b")));
    QVERIFY(m_library->scan({ m_music }, options()).refused.isEmpty());
    QCOMPARE(bytesOf(hidden), QByteArray("half"));
    QCOMPARE(bytesOf(outside), QByteArray("half"));
}

void LibraryScanLeftoversTest::aHeldSetAsideFileIsLeftAndNotSaid()
{
    // L-SETASIDE, N2 of H1's review: Organise holds the file it set aside until it is trashed or
    // put back. A held one is left where it is, whatever its age, and not said.
    const QString waiting = m_music + QStringLiteral("/a/.linuxbee-replaced-1");
    QVERIFY(put(waiting + QStringLiteral("/x.flac"), "the old one"));
    const Held hold(waiting + QStringLiteral("/x.flac"));
    QVERIFY(hold.fd >= 0);
    const ScanReport r = m_library->scan({ m_music }, options());
    QVERIFY(r.refused.isEmpty());
    QCOMPARE(bytesOf(waiting + QStringLiteral("/x.flac")), QByteArray("the old one"));
    QVERIFY(!there(m_music + QStringLiteral("/a/x.flac")));
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideKept, QStringList());
}

void LibraryScanLeftoversTest::theMonitorsScannerDoesNotSweep()
{
    // FM-LIBRARY, N6 of H1's review: the folder monitor's scanner is a scan nobody asked for, so
    // it neither puts back nor removes anything.
    const QString waiting = m_music + QStringLiteral("/a/.linuxbee-replaced-1");
    const QString leftover = m_music + QStringLiteral("/a/.lbpart-abc123-x.mp3");
    QVERIFY(put(waiting + QStringLiteral("/x.flac"), "the old one"));
    QVERIFY(put(leftover, "half"));
    const FolderMonitor::Scanner scanner
        = libraryScanner(m_library.get(), QStringLiteral("Music"), [] { return kNow; });
    QVERIFY(scanner({ m_music }).refused.isEmpty());
    QCOMPARE(bytesOf(waiting + QStringLiteral("/x.flac")), QByteArray("the old one"));
    QCOMPARE(bytesOf(leftover), QByteArray("half"));
}

QTEST_GUILESS_MAIN(LibraryScanLeftoversTest)
#include "tst_library_scan_leftovers.moc"
