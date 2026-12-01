// LOCKED ACCEPTANCE TEST (the tidy opens a trash at a disk's top only as the trash spec allows; it
// removes the half-made records linuxBee left; fix-h2a2b). Written by the reviewer, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/delete-files.md (FD-TIDY, FD-TIDY-ROOT, FD-TIDY-SPARE) and
// tag-safe-save.md (NM-SCRATCH-HOLD). `tidyTrashesAt(home, top)` tidies the data folder's trash
// `home` and the two trashes at the top `top` of a disk, as `tidyTrashesFor` does once it has
// chosen them; here `top` is a folder this test makes. LINUXBEE_LEFTOVER_AGE is 0 except where a
// row says. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "files/trashtidy.h"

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

bool linkTo(const QString &target, const QString &link)
{
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(link).constData())
        == 0;
}

bool mode(const QString &path, mode_t bits)
{
    return ::chmod(QFile::encodeName(path).constData(), bits) == 0;
}

QString uid()
{
    return QString::number(::getuid());
}

// A trash at `root`: its two folders, and a record there with no file.
bool orphanIn(const QString &root, const char *name = "orphan.mp3")
{
    return QDir().mkpath(root + QStringLiteral("/files"))
        && put(root + QStringLiteral("/info/") + QLatin1String(name) + QStringLiteral(".trashinfo"),
            "[Trash Info]\nPath=/x/" + QByteArray(name) + "\n");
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

class TrashTidyRootsTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void aSharedTrashWithoutTheStickyBitIsNotTidied();
    void aSharedTrashWithTheStickyBitIsTidied();
    void aSharedTrashThatIsALinkIsNotTidied();
    void aSharedTrashWhoseUserFolderIsALinkIsNotTidied();
    void anOwnTrashThatIsALinkIsNotTidied();
    void anOwnTrashIsTidied();
    void aHalfMadeRecordIsRemovedAndNamed();
    void aHalfMadeRecordSomebodyHoldsStays();
    void aYoungHalfMadeRecordStays();
    void onlyTheExactShapeIsRemoved();
    void aHalfMadeRecordInFilesStays();
    void aFileRenamedOntoAHalfMadeRecordStays();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_home;
    QString m_top;
};

void TrashTidyRootsTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    const QString base = QFileInfo(m_dir->path()).canonicalFilePath();
    m_home = base + QStringLiteral("/data/Trash");
    m_top = base + QStringLiteral("/top");
    QVERIFY(QDir().mkpath(m_home + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(m_home + QStringLiteral("/info")));
    QVERIFY(QDir().mkpath(m_top));
}

void TrashTidyRootsTest::cleanup()
{
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void TrashTidyRootsTest::aSharedTrashWithoutTheStickyBitIsNotTidied()
{
    // FD-TIDY-ROOT (H2b's review, note 3 and probe 4b): Qt does not use `$top/.Trash` without the
    // sticky bit, so neither does the tidy.
    const QString shared = m_top + QStringLiteral("/.Trash");
    QVERIFY(QDir().mkpath(shared));
    QVERIFY(mode(shared, 0777));
    QVERIFY(orphanIn(shared + QLatin1Char('/') + uid()));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(
        there(shared + QLatin1Char('/') + uid() + QStringLiteral("/info/orphan.mp3.trashinfo")));
}

void TrashTidyRootsTest::aSharedTrashWithTheStickyBitIsTidied()
{
    const QString shared = m_top + QStringLiteral("/.Trash");
    QVERIFY(QDir().mkpath(shared));
    QVERIFY(mode(shared, 01777));
    QVERIFY(orphanIn(shared + QLatin1Char('/') + uid()));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 1);
    QVERIFY(
        !there(shared + QLatin1Char('/') + uid() + QStringLiteral("/info/orphan.mp3.trashinfo")));
}

void TrashTidyRootsTest::aSharedTrashThatIsALinkIsNotTidied()
{
    const QString elsewhere = m_dir->path() + QStringLiteral("/elsewhere");
    QVERIFY(QDir().mkpath(elsewhere));
    QVERIFY(mode(elsewhere, 01777));
    QVERIFY(orphanIn(elsewhere + QLatin1Char('/') + uid(), "victim.mp3"));
    QVERIFY(linkTo(elsewhere, m_top + QStringLiteral("/.Trash")));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(
        there(elsewhere + QLatin1Char('/') + uid() + QStringLiteral("/info/victim.mp3.trashinfo")));
}

void TrashTidyRootsTest::aSharedTrashWhoseUserFolderIsALinkIsNotTidied()
{
    const QString shared = m_top + QStringLiteral("/.Trash");
    QVERIFY(QDir().mkpath(shared));
    QVERIFY(mode(shared, 01777));
    const QString elsewhere = m_dir->path() + QStringLiteral("/elsewhere");
    QVERIFY(orphanIn(elsewhere, "victim.mp3"));
    QVERIFY(linkTo(elsewhere, shared + QLatin1Char('/') + uid()));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(elsewhere + QStringLiteral("/info/victim.mp3.trashinfo")));
}

void TrashTidyRootsTest::anOwnTrashThatIsALinkIsNotTidied()
{
    // H2b's review, probe 4c: `.Trash-$uid` a link; the aged record in the folder it leads to
    // survives.
    const QString elsewhere = m_dir->path() + QStringLiteral("/elsewhere");
    QVERIFY(orphanIn(elsewhere, "victim.mp3"));
    QVERIFY(linkTo(elsewhere, m_top + QStringLiteral("/.Trash-") + uid()));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(elsewhere + QStringLiteral("/info/victim.mp3.trashinfo")));
}

void TrashTidyRootsTest::anOwnTrashIsTidied()
{
    // And the home trash as well, as before.
    QVERIFY(orphanIn(m_top + QStringLiteral("/.Trash-") + uid()));
    QVERIFY(orphanIn(m_home, "home.mp3"));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedRecords, 2);
    QVERIFY(!there(
        m_top + QStringLiteral("/.Trash-") + uid() + QStringLiteral("/info/orphan.mp3.trashinfo")));
    QVERIFY(!there(m_home + QStringLiteral("/info/home.mp3.trashinfo")));
}

void TrashTidyRootsTest::aHalfMadeRecordIsRemovedAndNamed()
{
    // FD-TIDY-SPARE: the spare of a record rewrite (O-REPLACED) that a kill left, in the home
    // trash and in a top one.
    const QString own = m_top + QStringLiteral("/.Trash-") + uid();
    QVERIFY(QDir().mkpath(own + QStringLiteral("/files")));
    QVERIFY(put(m_home + QStringLiteral("/info/.lbrec-AbCdEf"), "half"));
    QVERIFY(put(own + QStringLiteral("/info/.lbrec-x1Y2z3"), "half"));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedSpares,
        QStringList({ m_home + QStringLiteral("/info/.lbrec-AbCdEf"),
            own + QStringLiteral("/info/.lbrec-x1Y2z3") }));
    QVERIFY(!there(m_home + QStringLiteral("/info/.lbrec-AbCdEf")));
    QVERIFY(!there(own + QStringLiteral("/info/.lbrec-x1Y2z3")));
    QCOMPARE(t.removedRecords, 0);
}

void TrashTidyRootsTest::aHalfMadeRecordSomebodyHoldsStays()
{
    const QString spare = m_home + QStringLiteral("/info/.lbrec-AbCdEf");
    QVERIFY(put(spare, "half"));
    const Held hold(spare);
    QVERIFY(hold.fd >= 0);
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QVERIFY(there(spare));
    QCOMPARE(t.removedSpares, QStringList());
}

void TrashTidyRootsTest::aYoungHalfMadeRecordStays()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    const QString spare = m_home + QStringLiteral("/info/.lbrec-AbCdEf");
    QVERIFY(put(spare, "half"));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QVERIFY(there(spare));
    QCOMPARE(t.removedSpares, QStringList());
}

void TrashTidyRootsTest::onlyTheExactShapeIsRemoved()
{
    // `.lbrec-` and six letters or digits, a regular file, not a link.
    const QString info = m_home + QStringLiteral("/info/");
    const QStringList kept = { QStringLiteral(".lbrec-AbCdE"), QStringLiteral(".lbrec-AbCdEfG"),
        QStringLiteral(".lbrec-AbC_Ef"), QStringLiteral("x.lbrec-AbCdEf"),
        QStringLiteral(".lbrec-AbCdEf.tmp") };
    for (const QString &name : kept)
        QVERIFY(put(info + name, "keep"));
    const QString outside = m_dir->path() + QStringLiteral("/outside");
    QVERIFY(put(outside, "not ours"));
    QVERIFY(linkTo(outside, info + QStringLiteral(".lbrec-L1nk00")));
    QVERIFY(QDir().mkpath(info + QStringLiteral(".lbrec-F0ld3r")));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QCOMPARE(t.removedSpares, QStringList());
    for (const QString &name : kept)
        QVERIFY2(there(info + name), qPrintable(name));
    QVERIFY(there(info + QStringLiteral(".lbrec-L1nk00")));
    QVERIFY(there(info + QStringLiteral(".lbrec-F0ld3r")));
    QCOMPARE(QFile(outside).size(), qint64(8));
}

void TrashTidyRootsTest::aHalfMadeRecordInFilesStays()
{
    // Only `info` holds them: a file in `files` is a trashed file, whatever its name.
    const QString trashed = m_home + QStringLiteral("/files/.lbrec-AbCdEf");
    QVERIFY(put(trashed, "a trashed file"));
    QVERIFY(put(m_home + QStringLiteral("/info/.lbrec-AbCdEf.trashinfo"),
        "[Trash Info]\nPath=/x/.lbrec-AbCdEf\n"));
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    QVERIFY(there(trashed));
    QCOMPARE(t.removedSpares, QStringList());
}

void TrashTidyRootsTest::aFileRenamedOntoAHalfMadeRecordStays()
{
    // NM-SCRATCH-HOLD: a file another program renames onto the name after the tidy opened the
    // spare is not removed (ScratchIo's flock is where it is played).
    const QString spare = m_home + QStringLiteral("/info/.lbrec-AbCdEf");
    const QString theirs = m_home + QStringLiteral("/info/theirs.tmp");
    QVERIFY(put(spare, "half"));
    QVERIFY(put(theirs, "another program's"));
    const std::function<int(int, int)> saved = scratchIo().flock;
    bool swapped = false;
    scratchIo().flock = [&](int fd, int operation) {
        if (!swapped && (operation & LOCK_EX))
            swapped = ::rename(QFile::encodeName(theirs).constData(),
                          QFile::encodeName(spare).constData())
                == 0;
        return ::flock(fd, operation);
    };
    const TrashTidy t = tidyTrashesAt(m_home, m_top);
    scratchIo().flock = saved;
    QVERIFY2(swapped, "the tidy never asked to hold the spare");
    QFile file(spare);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("another program's"));
    QCOMPARE(t.removedSpares, QStringList());
}

QTEST_GUILESS_MAIN(TrashTidyRootsTest)
#include "tst_trash_tidy_roots.moc"
