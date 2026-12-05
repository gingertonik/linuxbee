// LOCKED ACCEPTANCE TEST (SAFE-COPY-2: the copy has the source's mode from its creation; a refused
// copy name says why; the leftover sweep never takes a name of a file that has another). Written by
// the planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (WS-COPY, WS-KILLED, SAFE-COPY-2). The review of
// SAFE-COPY, items 1, 2 and 4. Every file is made here, in a folder of the test's own.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tags/savecopy.h"
#include "tags/tagwriter.h"

using namespace linuxbee;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

mode_t modeOf(const QString &path)
{
    struct stat info { };
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0 ? (info.st_mode & 07777) : 0;
}

nlink_t linksOf(const QString &path)
{
    struct stat info { };
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0 ? info.st_nlink : 0;
}

}

class TagSaveCopyRound2Test : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void theCopyHasTheSourcesModeFromItsCreation_data();
    void theCopyHasTheSourcesModeFromItsCreation();
    void aTakenCopyNameSaysWhy();
    void theSweepNeverTakesANameOfAFileWithAnother();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
    mode_t m_umask = 022;
};

void TagSaveCopyRound2Test::init()
{
    QVERIFY(m_dir.isValid());
    m_umask = ::umask(022);
}

void TagSaveCopyRound2Test::cleanup()
{
    tags::setSaveCopyIo(nullptr);
    ::umask(m_umask);
}

QString TagSaveCopyRound2Test::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagSaveCopyRound2Test::theCopyHasTheSourcesModeFromItsCreation_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("0600") << 0600;
    QTest::newRow("0664, under umask 022") << 0664;
    QTest::newRow("0640") << 0640;
}

void TagSaveCopyRound2Test::theCopyHasTheSourcesModeFromItsCreation()
{
    // The mode is set on the new file before any byte goes into it.
    QFETCH(int, mode);
    const QString from = place("a.mp3");
    put(from, QByteArray(4096, 'm'));
    QVERIFY(::chmod(QFile::encodeName(from).constData(), mode_t(mode)) == 0);
    const QString to = from + QStringLiteral(".lbsave-abcdef");
    tags::CopyIo io;
    const tags::CopyIo real;
    QList<QByteArray> calls;
    mode_t setTo = 0;
    io.fchmod = [&](int fd, mode_t m) {
        calls << "fchmod";
        setTo = m;
        return real.fchmod(fd, m);
    };
    io.clone = [&](int to, int from) {
        calls << "clone";
        return real.clone(to, from);
    };
    io.write = [&](int fd, const void *buffer, size_t size) {
        calls << "write";
        return real.write(fd, buffer, size);
    };
    QCOMPARE(tags::copyToNewFile(from, to, io), QString());
    QVERIFY(!calls.isEmpty());
    QCOMPARE(calls.first(), QByteArray("fchmod"));
    QCOMPARE(int(setTo), mode);
    QCOMPARE(int(modeOf(to)), mode);
    QCOMPARE(bytesOf(to), bytesOf(from));
}

void TagSaveCopyRound2Test::aTakenCopyNameSaysWhy()
{
    // The save's own copy finds its name taken: Failed, with the reason, the file as it was.
    const QString path = place("a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    const QByteArray before = bytesOf(path);
    tags::CopyIo io;
    const tags::CopyIo real;
    io.open = [real](const char *p, int flags, mode_t m) {
        if (flags & O_CREAT) {
            errno = EEXIST;
            return -1;
        }
        return real.open(p, flags, m);
    };
    tags::setSaveCopyIo(&io);
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    const WriteResult wrote = writeTags(path, change);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QCOMPARE(wrote.problems,
        QStringList { QStringLiteral("the copy for the save could not be made: another file is at the copy's name") });
    QCOMPARE(bytesOf(path), before);
}

void TagSaveCopyRound2Test::theSweepNeverTakesANameOfAFileWithAnother()
{
    // WS-KILLED: a hard link with a leftover's shape, to a file of the user's, stays; so does its
    // file's second name. A plain leftover of this file beside it still goes.
    const QString path = place("a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    const QString folder = QFileInfo(path).absolutePath();
    const QString keep = folder + QStringLiteral("/keep-me");
    put(keep, "a file of the user's with two names");
    const QString linked = folder + QStringLiteral("/.lbsave-abc123-a.mp3");
    QVERIFY(::link(QFile::encodeName(keep).constData(), QFile::encodeName(linked).constData()) == 0);
    const QString leftover = folder + QStringLiteral("/.lbsave-zzz999-a.mp3");
    put(leftover, "a half-made copy");
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QVERIFY(QFileInfo::exists(linked));
    QCOMPARE(int(linksOf(keep)), 2);
    QCOMPARE(bytesOf(keep), QByteArray("a file of the user's with two names"));
    QVERIFY(!QFileInfo::exists(leftover));
}

QTEST_MAIN(TagSaveCopyRound2Test)
#include "tst_tagsave_copy_round2.moc"
