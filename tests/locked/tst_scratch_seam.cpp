// LOCKED ACCEPTANCE TEST (checks that only a seam can reach; fix-h2a2a). Written by the reviewer,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A
// test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (NM-SCRATCH-HOLD, ScratchIo), convert.md (C-CLEAN),
// organise.md (O-REPLACED) and library.md (L-LEFTOVERS). The review of fix-h2a1 found six checks a
// test could not reach; these rows reach them. ScratchIo's `flock` is where another program is
// played: it runs at the moment linuxBee asks for a hold, which is after the file is opened and
// before the identity is checked. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>
#include <cstdio>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "convert/converter.h"
#include "files/names.h"
#include "library/library.h"
#include "organise/organiser.h"
#include "organise/transfer_io.h"

using namespace linuxbee;

namespace {

const QDateTime kNow = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
const QString kMp3 = QStringLiteral("Adele/21/01-11 Someone like You.mp3");

QString fixture(const char *name)
{
    return QStringLiteral(LINUXBEE_TEST_DATA "/") + QLatin1String(name);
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

// The path an open descriptor of this process names now.
QString pathOf(int fd)
{
    return QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd));
}

// A hook on ScratchIo's flock for as long as the object lives. `before` runs at each exclusive
// lock asked for, with the path of the file, before the real call.
struct OnLock {
    std::function<int(int, int)> saved = scratchIo().flock;
    explicit OnLock(std::function<void(const QString &path)> before)
    {
        scratchIo().flock = [before](int fd, int operation) {
            if (operation & LOCK_EX)
                before(pathOf(fd));
            return ::flock(fd, operation);
        };
    }
    ~OnLock() { scratchIo().flock = saved; }
    OnLock(const OnLock &) = delete;
    OnLock &operator=(const OnLock &) = delete;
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

class ScratchSeamTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aFileRenamedOntoALeftoverIsNotRemoved();
    void aPartFileSwappedAfterTheTagsIsNotPlaced();
    void aTargetSomebodyHoldsIsNotReplaced();
    void organiseHoldsTheFileItSetsAside();
    void theSetAsideNeverFallsBackToARename();

private:
    OrganiseOptions replacing() const;
    QString script(const char *name, const QByteArray &body);
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void ScratchSeamTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/t%1").arg(++m_counter);
    QVERIFY(QDir().mkpath(m_work));
    qputenv("XDG_DATA_HOME", QFile::encodeName(m_work + QStringLiteral("/data")));
}

OrganiseOptions ScratchSeamTest::replacing() const
{
    OrganiseOptions o;
    o.targetRoot = m_work + QStringLiteral("/out");
    o.replaceExisting = true;
    o.replaced = OrganiseOptions::Replaced::Delete;
    return o;
}

QString ScratchSeamTest::script(const char *name, const QByteArray &body)
{
    const QString path = m_dir.filePath(QLatin1String(name));
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write("#!/bin/sh\nfor a in \"$@\"; do out=$a; done\n" + body);
        file.close();
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    return path;
}

void ScratchSeamTest::aFileRenamedOntoALeftoverIsNotRemoved()
{
    // L-LEFTOVERS (the review's X): another program renames its own file onto a leftover's name
    // after the sweep has opened the leftover. The name no longer names the file held, so nothing
    // is removed: the other program's file stays, whole.
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    const QString music = m_work + QStringLiteral("/music");
    const QString leftover = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    const QString theirs = music + QStringLiteral("/theirs.tmp");
    QVERIFY(put(leftover, "half"));
    QVERIFY(put(theirs, "another program's file"));
    std::unique_ptr<Library> library = Library::open(m_work + QStringLiteral("/library.db"));
    QVERIFY(library);
    bool swapped = false;
    ScanReport r;
    {
        const OnLock onLock([&](const QString &path) {
            if (!swapped && path == leftover)
                swapped = ::rename(QFile::encodeName(theirs).constData(),
                              QFile::encodeName(leftover).constData())
                    == 0;
        });
        ScanOptions o;
        o.category = QStringLiteral("Music");
        o.now = kNow;
        r = library->scan({ music }, o);
    }
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
    QVERIFY2(swapped, "the sweep never asked to hold the leftover");
    QCOMPARE(bytesOf(leftover), QByteArray("another program's file"));
    QCOMPARE(r.leftoversRemoved, QStringList());
}

void ScratchSeamTest::aPartFileSwappedAfterTheTagsIsNotPlaced()
{
    // C-CLEAN (the review's C2): after the tags are carried, the converter holds the new file at
    // the part file's path. Another program's file put there at that moment is not put in place.
    const QString stranger = m_work + QStringLiteral("/stranger.mp3");
    QVERIFY(QFile::copy(fixture("convert/tone.mp3"), stranger));
    ConvertJob job;
    job.source = fixture("convert/tone.flac");
    job.destination = m_work + QStringLiteral("/z.mp3");
    const auto preset = encoderPreset(QStringLiteral("mp3-320"));
    QVERIFY(preset);
    job.settings = preset->settings;
    job.ffmpegPath = script("copies.sh",
        "cp '" + QFile::encodeName(fixture("convert/tone.mp3")) + "' \"$out\" || exit 1\nexit 0\n");
    int partLocks = 0;
    ConvertResult r;
    {
        const OnLock onLock([&](const QString &path) {
            if (!QFileInfo(path).fileName().startsWith(QStringLiteral(".lbpart-")))
                return;
            if (++partLocks == 2)
                ::rename(
                    QFile::encodeName(stranger).constData(), QFile::encodeName(path).constData());
        });
        r = convertFile(job);
    }
    QVERIFY2(partLocks >= 2, "the part file was not held again after the tags were carried");
    QCOMPARE(r.status, ConvertResult::Status::Failed);
    QCOMPARE(r.message,
        QStringLiteral("the converted file was replaced by another program while it was made; it "
                       "was not put in place"));
    QVERIFY(!QFileInfo::exists(job.destination));
}

void ScratchSeamTest::aTargetSomebodyHoldsIsNotReplaced()
{
    // O-REPLACED (the review's T): a target another program holds is not set aside: the entry
    // fails with the spec's words, and both files are as they were.
    const QString source = m_work + QStringLiteral("/in/x.mp3");
    const QString target = m_work + QStringLiteral("/out/") + kMp3;
    QVERIFY(QDir().mkpath(m_work + QStringLiteral("/in")));
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), source));
    QVERIFY(put(target, "the old one"));
    const OrganiseOptions o = replacing();
    const QList<PlannedMove> plan = planOrganise({ source }, o);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().replaces);
    const Held hold(target);
    QVERIFY(hold.fd >= 0);
    const OrganiseReport report = executeOrganise(plan, o);
    QCOMPARE(report.outcomes.value(0).status, MoveOutcome::Status::Failed);
    QCOMPARE(report.outcomes.value(0).message, QStringLiteral("the file at the target is in use"));
    QCOMPARE(bytesOf(target), QByteArray("the old one"));
    QCOMPARE(bytesOf(source), bytesOf(fixture("tags/basic.mp3")));
}

void ScratchSeamTest::organiseHoldsTheFileItSetsAside()
{
    // O-REPLACED, N2 (the review's T2): Organise asks to hold the file it replaces, at its own
    // name, before it is set aside.
    const QString source = m_work + QStringLiteral("/in/x.mp3");
    const QString target = m_work + QStringLiteral("/out/") + kMp3;
    QVERIFY(QDir().mkpath(m_work + QStringLiteral("/in")));
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), source));
    QVERIFY(put(target, "the old one"));
    const OrganiseOptions o = replacing();
    QStringList asked;
    OrganiseReport report;
    {
        const OnLock onLock([&](const QString &path) { asked.append(path); });
        report = executeOrganise(planOrganise({ source }, o), o);
    }
    QCOMPARE(report.outcomes.value(0).status, MoveOutcome::Status::Done);
    QVERIFY2(asked.contains(target), qPrintable(asked.join(QStringLiteral(", "))));
    QCOMPARE(bytesOf(target), bytesOf(fixture("tags/basic.mp3")));
}

void ScratchSeamTest::theSetAsideNeverFallsBackToARename()
{
    // O-REPLACED (the review's U): the set-aside goes through setAsideRename with the calls in
    // OrganiseOptions::io. A disk with neither a never-replacing rename (EINVAL) nor second names
    // (EPERM) refuses it: the entry fails with the spec's words, both files are where they were,
    // and no waiting folder is left. A plain rename would have set it aside.
    const QString source = m_work + QStringLiteral("/in/x.mp3");
    const QString target = m_work + QStringLiteral("/out/") + kMp3;
    QVERIFY(QDir().mkpath(m_work + QStringLiteral("/in")));
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), source));
    QVERIFY(put(target, "the old one"));
    organise::TransferIo io;
    io.renameNoReplace = [](const char *, const char *) {
        errno = EINVAL;
        return -1;
    };
    io.link = [](const char *, const char *) {
        errno = EPERM;
        return -1;
    };
    OrganiseOptions o = replacing();
    o.io = &io;
    const OrganiseReport report = executeOrganise(planOrganise({ source }, o), o);
    QCOMPARE(report.outcomes.value(0).status, MoveOutcome::Status::Failed);
    QCOMPARE(report.outcomes.value(0).message,
        QStringLiteral("could not put the file being replaced aside"));
    QCOMPARE(bytesOf(target), QByteArray("the old one"));
    QCOMPARE(bytesOf(source), bytesOf(fixture("tags/basic.mp3")));
    const QStringList left = QDir(QFileInfo(target).absolutePath())
                                 .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    QCOMPARE(left, QStringList({ QFileInfo(target).fileName() }));
}

QTEST_GUILESS_MAIN(ScratchSeamTest)
#include "tst_scratch_seam.moc"
