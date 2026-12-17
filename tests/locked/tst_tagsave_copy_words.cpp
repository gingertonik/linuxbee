// LOCKED ACCEPTANCE TEST (WORDS-COPY: a copy that cannot be made says why, and a failed save never
// says "could not be made" twice). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (WS-ORDER 2, WS-COPY). The review of SAFE-COPY-2: a copy
// refused for any reason but a taken name or a full disk was said as "the copy for the save could not
// be made: the copy could not be made". Every failure here is made by a stand-in for one system call;
// every file is in a folder of the test's own.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "tags/savecopy.h"
#include "tags/tagwriter.h"

using namespace linuxbee;

namespace {

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

// The real calls, with the open of the source (no O_CREAT) or of the copy (O_CREAT) refused with `why`.
tags::CopyIo refusingOpen(bool ofTheCopy, int why)
{
    tags::CopyIo io;
    const tags::CopyIo real;
    io.open = [real, ofTheCopy, why](const char *path, int flags, mode_t mode) {
        if (bool(flags & O_CREAT) == ofTheCopy) {
            errno = why;
            return -1;
        }
        return real.open(path, flags, mode);
    };
    return io;
}

QString systemWords(int why)
{
    return QString::fromLocal8Bit(std::strerror(why));
}

}

class TagSaveCopyWordsTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void aSongThatCannotBeReadIsSaid();
    void aFolderThatRefusesIsSaid();
    void aReadOnlyDiskIsSaid();
    void anyOtherErrorInTheSystemsWords();
    void aFailedSaveSaysItOnce();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagSaveCopyWordsTest::init()
{
    QVERIFY(m_dir.isValid());
}

void TagSaveCopyWordsTest::cleanup()
{
    tags::setSaveCopyIo(nullptr);
}

QString TagSaveCopyWordsTest::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagSaveCopyWordsTest::aSongThatCannotBeReadIsSaid()
{
    const QString from = place("a.mp3");
    put(from, "the music file");
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    QCOMPARE(tags::copyToNewFile(from, to, refusingOpen(false, EACCES)), QStringLiteral("the file could not be read"));
    QVERIFY(!QFileInfo::exists(to));
}

void TagSaveCopyWordsTest::aFolderThatRefusesIsSaid()
{
    const QString from = place("a.mp3");
    put(from, "the music file");
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    QCOMPARE(tags::copyToNewFile(from, to, refusingOpen(true, EACCES)), QStringLiteral("the folder could not be written"));
    QCOMPARE(tags::copyToNewFile(from, to, refusingOpen(true, EPERM)), QStringLiteral("the folder could not be written"));
}

void TagSaveCopyWordsTest::aReadOnlyDiskIsSaid()
{
    const QString from = place("a.mp3");
    put(from, "the music file");
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    QCOMPARE(tags::copyToNewFile(from, to, refusingOpen(true, EROFS)), QStringLiteral("the disk is read-only"));
}

void TagSaveCopyWordsTest::anyOtherErrorInTheSystemsWords()
{
    // An error of the medium while the bytes are copied (the disk cannot share them): the system's
    // own words, and the copy made here is taken away.
    const QString from = place("a.mp3");
    put(from, QByteArray(3 * 1024 * 1024, 'm'));
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    tags::CopyIo io;
    io.clone = [](int, int) {
        errno = EOPNOTSUPP;
        return -1;
    };
    io.write = [](int, const void *, size_t) -> ssize_t {
        errno = EIO;
        return -1;
    };
    QCOMPARE(tags::copyToNewFile(from, to, io), systemWords(EIO));
    QVERIFY(!QFileInfo::exists(to));
    // And opening the copy refused for a reason with no words of its own here.
    QCOMPARE(tags::copyToNewFile(from, to, refusingOpen(true, EMFILE)), systemWords(EMFILE));
}

void TagSaveCopyWordsTest::aFailedSaveSaysItOnce()
{
    const QString path = place("a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    const tags::CopyIo io = refusingOpen(true, EACCES);
    tags::setSaveCopyIo(&io);
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    const WriteResult result = writeTags(path, change);
    QCOMPARE(int(result.status), int(WriteResult::Status::Failed));
    QCOMPARE(result.problems, QStringList { QStringLiteral("the copy for the save could not be made: the folder could not be written") });
    QCOMPARE(result.problems.join(QLatin1Char(' ')).count(QStringLiteral("could not be made")), 1);
}

QTEST_MAIN(TagSaveCopyWordsTest)
#include "tst_tagsave_copy_words.moc"
