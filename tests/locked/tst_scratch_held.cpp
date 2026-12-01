// LOCKED ACCEPTANCE TEST (a writer holds its scratch file; fix-h2a1). Written by the reviewer,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A
// test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (NM-SCRATCH, WS-KILLED), convert.md (C-CLEAN) and
// organise.md (O-SPARE, O-REPLACED). Each writer holds `flock` on the scratch file it makes, from
// when it is made until it is renamed or removed; a cleaner never takes a file somebody holds.
// `flock` locks belong to an open file description, so a second open in this same process is
// refused while the writer holds its own: that is how this test plays the other program. Every
// file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "convert/converter.h"
#include "organise/transfer.h"
#include "organise/transfer_io.h"
#include "tags/tagwriter.h"

using namespace linuxbee;

namespace {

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
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// The test's own hold on a file, as another program's: open and flock(LOCK_EX), let go at the end.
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

// Whether a file is held by somebody else: a fresh open is refused the lock (EWOULDBLOCK). -1
// when it cannot be opened at all.
int heldByAnother(const QString &path)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    const bool refused = ::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd);
    return refused ? 1 : 0;
}

struct stat statOf(const QString &path)
{
    struct stat info { };
    ::lstat(QFile::encodeName(path).constData(), &info);
    return info;
}

linuxbee::EncoderSettings mp3()
{
    const auto p = linuxbee::encoderPreset(QStringLiteral("mp3-320"));
    return p ? p->settings : linuxbee::EncoderSettings();
}

TagChanges title(const QString &text)
{
    TagChanges c;
    c.fields.insert(QStringLiteral("Title"), { text });
    return c;
}

}

class ScratchHeldTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aConversionLeavesAHeldLeftover();
    void theConverterHoldsItsPartFile();
    void aPartFileReplacedUnderItIsNotPlaced();
    void aSaveLeavesAHeldLeftover();
    void theSaveHoldsItsCopy();
    void theSpareCopyIsHeldWhileItIsWritten();
    void aSetAsideWithNoSecondNameIsRefused();
    void aSetAsideBySecondNameKeepsTheFileAndItsHold();

private:
    QString script(const char *name, const QByteArray &body);
    QStringList names(const QString &folder) const;
    QTemporaryDir m_dir;
    QString m_work;
    int m_counter = 0;
};

void ScratchHeldTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/t%1").arg(++m_counter);
    QVERIFY(QDir().mkpath(m_work));
}

QString ScratchHeldTest::script(const char *name, const QByteArray &body)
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

QStringList ScratchHeldTest::names(const QString &folder) const
{
    QStringList out = QDir(folder).entryList(QDir::Files | QDir::Hidden | QDir::System);
    out.sort();
    return out;
}

void ScratchHeldTest::aConversionLeavesAHeldLeftover()
{
    // C-CLEAN: a leftover of this destination that somebody holds is somebody's conversion at work;
    // it is left. One that nobody holds goes, as before (tst_convert_part).
    const QString held = m_work + QStringLiteral("/.lbpart-abc123-x.mp3");
    const QString free = m_work + QStringLiteral("/.lbpart-zz99zz-x.mp3");
    QVERIFY(put(held, "at work"));
    QVERIFY(put(free, "half"));
    const Held hold(held);
    QVERIFY(hold.fd >= 0);
    ConvertJob job;
    job.source = fixture("convert/tone.flac");
    job.destination = m_work + QStringLiteral("/x.mp3");
    job.settings = mp3();
    job.ffmpegPath = script("copies.sh",
        "cp '" + QFile::encodeName(fixture("convert/tone.mp3")) + "' \"$out\" || exit 1\nexit 0\n");
    QCOMPARE(convertFile(job).status, ConvertResult::Status::Converted);
    QCOMPARE(bytesOf(held), QByteArray("at work"));
    QVERIFY(!QFileInfo::exists(free));
}

void ScratchHeldTest::theConverterHoldsItsPartFile()
{
    // C-CLEAN: the converter makes the part file itself and holds it while ffmpeg writes it. Asked
    // while the encoder is still at work (a progress report), another open is refused the lock.
    ConvertJob job;
    job.source = fixture("convert/tone.flac");
    job.destination = m_work + QStringLiteral("/y.mp3");
    job.settings = mp3();
    job.ffmpegPath = script("slowcopy.sh",
        "cp '" + QFile::encodeName(fixture("convert/tone.mp3"))
            + "' \"$out\" || exit 1\necho out_time_us=100000\nsleep 0.3\nexit 0\n");
    int looked = 0;
    int refused = 0;
    const QString work = m_work;
    const ConvertResult r = convertFile(job, [&](double fraction) {
        if (fraction > 0.0 && fraction < 1.0) {
            const QStringList parts
                = QDir(work).entryList({ QStringLiteral(".lbpart-*") }, QDir::Files | QDir::Hidden);
            for (const QString &part : parts) {
                ++looked;
                if (heldByAnother(work + QLatin1Char('/') + part) == 1)
                    ++refused;
            }
        }
        return true;
    });
    QCOMPARE(r.status, ConvertResult::Status::Converted);
    QVERIFY2(looked > 0, "no part file was seen while the encoder ran");
    QCOMPARE(refused, looked);
    QCOMPARE(names(m_work), QStringList({ QStringLiteral("y.mp3") }));
}

void ScratchHeldTest::aPartFileReplacedUnderItIsNotPlaced()
{
    // C-CLEAN: the converter's lock is on the file it made. An encoder that puts another file at
    // the path (removes it and writes a new one) leaves the lock on nothing, so the result is not
    // put in place: nothing is at the destination, the reason is said, and the stranger at the part
    // file's path is not removed (it is not the file the converter made).
    ConvertJob job;
    job.source = fixture("convert/tone.flac");
    job.destination = m_work + QStringLiteral("/z.mp3");
    job.settings = mp3();
    job.ffmpegPath = script("replaces.sh",
        "rm -f \"$out\" || exit 1\ncp '" + QFile::encodeName(fixture("convert/tone.mp3"))
            + "' \"$out\" || exit 1\nexit 0\n");
    const ConvertResult r = convertFile(job);
    QCOMPARE(r.status, ConvertResult::Status::Failed);
    QCOMPARE(r.message,
        QStringLiteral("the converted file was replaced by another program while it was made; it "
                       "was not put in place"));
    QVERIFY(!QFileInfo::exists(job.destination));
    const QStringList left = names(m_work);
    QCOMPARE(left.size(), 1);
    QVERIFY2(left.first().startsWith(QStringLiteral(".lbpart-")), qPrintable(left.first()));
    QCOMPARE(
        bytesOf(m_work + QLatin1Char('/') + left.first()), bytesOf(fixture("convert/tone.mp3")));
}

void ScratchHeldTest::aSaveLeavesAHeldLeftover()
{
    // WS-KILLED: a leftover copy of this file that somebody holds is left; a free one goes.
    const QString path = m_work + QStringLiteral("/a.mp3");
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), path));
    QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    const QString held = m_work + QStringLiteral("/.lbsave-abc123-a.mp3");
    const QString free = m_work + QStringLiteral("/.lbsave-zz99zz-a.mp3");
    QVERIFY(put(held, "at work"));
    QVERIFY(put(free, "half"));
    const Held hold(held);
    QVERIFY(hold.fd >= 0);
    const WriteResult r = writeTags(path, title(QStringLiteral("Held Leftover")));
    QCOMPARE(r.status, WriteResult::Status::Ok);
    QCOMPARE(bytesOf(held), QByteArray("at work"));
    QVERIFY(!QFileInfo::exists(free));
}

void ScratchHeldTest::theSaveHoldsItsCopy()
{
    // WS-KILLED: the save holds its copy from when it is made until it replaces the original. At
    // the last moment before the swap (the hook), another open is refused the lock.
    const QString path = m_work + QStringLiteral("/b.mp3");
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), path));
    QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    int seen = -2;
    WriteOptions options;
    options.beforeReplace = [&seen](const QString &newVersion) {
        seen = heldByAnother(newVersion);
        return true;
    };
    QCOMPARE(writeTags(path, title(QStringLiteral("Held Copy")), options).status,
        WriteResult::Status::Ok);
    QCOMPARE(seen, 1);
}

void ScratchHeldTest::theSpareCopyIsHeldWhileItIsWritten()
{
    // O-SPARE: the `.lbmove-` file is held from when it is made. Asked from inside a write of the
    // bytes (the disk is made to refuse sharing them, so they are written), another open of it is
    // refused the lock.
    const QString source = m_work + QStringLiteral("/in.mp3");
    const QString target = m_work + QStringLiteral("/out/in.mp3");
    QVERIFY(QFile::copy(fixture("tags/basic.mp3"), source));
    QVERIFY(QDir().mkpath(m_work + QStringLiteral("/out")));
    organise::TransferIo io;
    io.clone = [](int, int) {
        errno = EOPNOTSUPP;
        return -1;
    };
    const auto write = io.write;
    const QString folder = m_work + QStringLiteral("/out");
    int looked = 0;
    int refused = 0;
    io.write = [&, write](int fd, const void *buffer, size_t size) {
        if (looked == 0) {
            const QStringList spares = QDir(folder).entryList(
                { QStringLiteral(".lbmove-*") }, QDir::Files | QDir::Hidden);
            for (const QString &spare : spares) {
                ++looked;
                if (heldByAnother(folder + QLatin1Char('/') + spare) == 1)
                    ++refused;
            }
        }
        return write(fd, buffer, size);
    };
    QCOMPARE(organise::transferFileWith(io, source, target, false), QString());
    QCOMPARE(looked, 1);
    QCOMPARE(refused, 1);
    QCOMPARE(bytesOf(target), bytesOf(source));
}

void ScratchHeldTest::aSetAsideWithNoSecondNameIsRefused()
{
    // O-REPLACED: the set-aside is a rename that never copies and never replaces. Where the disk
    // knows no never-replacing rename (EINVAL) and gives no second name either (EPERM), it is
    // refused with words: both names are as they were, and no plain rename and no write was made.
    const QString from = m_work + QStringLiteral("/x.mp3");
    const QString waiting = m_work + QStringLiteral("/.linuxbee-replaced-1");
    const QString to = waiting + QStringLiteral("/x.mp3");
    QVERIFY(put(from, "the old one"));
    QVERIFY(QDir().mkdir(waiting));
    const struct stat before = statOf(from);
    organise::TransferIo io;
    int renames = 0;
    int writes = 0;
    io.renameNoReplace = [](const char *, const char *) {
        errno = EINVAL;
        return -1;
    };
    io.link = [](const char *, const char *) {
        errno = EPERM;
        return -1;
    };
    const auto rename = io.rename;
    io.rename = [&renames, rename](const char *a, const char *b) {
        ++renames;
        return rename(a, b);
    };
    const auto write = io.write;
    io.write = [&writes, write](int fd, const void *buffer, size_t size) {
        ++writes;
        return write(fd, buffer, size);
    };
    const QString words = organise::setAsideRename(io, from, to);
    QVERIFY(!words.isEmpty());
    QCOMPARE(bytesOf(from), QByteArray("the old one"));
    QCOMPARE(statOf(from).st_ino, before.st_ino);
    QVERIFY(!QFileInfo::exists(to) && !QFileInfo(to).isSymLink());
    QCOMPARE(renames, 0);
    QCOMPARE(writes, 0);
}

void ScratchHeldTest::aSetAsideBySecondNameKeepsTheFileAndItsHold()
{
    // O-REPLACED: on EINVAL the set-aside gives the file a second name and takes the first away:
    // the same file, so a hold taken on it before (Organise's own) still holds it afterwards.
    const QString from = m_work + QStringLiteral("/x.mp3");
    const QString waiting = m_work + QStringLiteral("/.linuxbee-replaced-1");
    const QString to = waiting + QStringLiteral("/x.mp3");
    QVERIFY(put(from, "the old one"));
    QVERIFY(QDir().mkdir(waiting));
    const struct stat before = statOf(from);
    const Held hold(from);
    QVERIFY(hold.fd >= 0);
    organise::TransferIo io;
    io.renameNoReplace = [](const char *, const char *) {
        errno = EINVAL;
        return -1;
    };
    QCOMPARE(organise::setAsideRename(io, from, to), QString());
    QVERIFY(!QFileInfo::exists(from) && !QFileInfo(from).isSymLink());
    QCOMPARE(statOf(to).st_ino, before.st_ino);
    QCOMPARE(statOf(to).st_nlink, nlink_t(1));
    QCOMPARE(bytesOf(to), QByteArray("the old one"));
    QCOMPARE(heldByAnother(to), 1);
}

QTEST_GUILESS_MAIN(ScratchHeldTest)
#include "tst_scratch_held.moc"
