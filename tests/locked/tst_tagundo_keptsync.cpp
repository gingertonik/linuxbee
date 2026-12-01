// LOCKED ACCEPTANCE TEST (tag undo: the kept covers and their list are on the disk before a file
// loses its covers). Written by the reviewer, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md, UN-RECORD step 5 ("On the disk first", "the list"). The
// review of fix-undo-a5 (2026-12-01): no kept `.picture` file and no scratch folder was ever forced
// to the disk (N0), so a power cut after the save could leave a file without its cover and the
// cover's bytes nowhere; the list could be opened through a link, emptied instead of appended to, or
// waited on for ever when it is a FIFO (N2, N4). The calls that force things to the disk go through
// the seam `undoIo().fsync`; this test watches it, and names what each call forced by the file
// descriptor's link in /proc/self/fd.
//
// Every case works in a temporary folder, on copies of fixtures.
#include <QtTest>

#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using linuxbee::Picture;
using linuxbee::TagChanges;
using linuxbee::TagUndo;
using linuxbee::WriteResult;

namespace {

TagChanges noPictures()
{
    TagChanges change;
    change.pictures = QList<Picture>();
    return change;
}

int pictureCount(const QString &path)
{
    return int(linuxbee::readTags(path).tags.pictures.size());
}

QList<QJsonObject> lines(const QString &list)
{
    QList<QJsonObject> out;
    QFile file(list);
    if (!file.open(QIODevice::ReadOnly))
        return out;
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (!line.isEmpty())
            out.append(QJsonDocument::fromJson(line).object());
    }
    return out;
}

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

// What the seam saw, in order: the canonical path of each descriptor forced, and `WRITER` where
// the writer was called.
struct Watch {
    QStringList seen;
    std::function<int(int)> before;
    Watch()
    {
        before = linuxbee::undoIo().fsync;
        linuxbee::undoIo().fsync = [this](int fd) {
            seen.append(QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd)))
                            .canonicalFilePath());
            return ::fsync(fd);
        };
    }
    ~Watch() { linuxbee::undoIo().fsync = before; }
    TagUndo::Writer writer()
    {
        return [this](const QString &path, const TagChanges &changes) {
            seen.append(QStringLiteral("WRITER"));
            return linuxbee::writeTags(path, changes);
        };
    }
    qsizetype at(const QString &path) const
    {
        return seen.indexOf(QFileInfo(path).canonicalFilePath());
    }
};

} // namespace

class TagUndoKeptSyncTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void eachKeptPictureAndItsFolderAreOnTheDiskBeforeTheListAndTheWriter();
    void withNoListThePicturesAreStillOnTheDiskBeforeTheWriter();
    void twoFilesInOneStepLeaveTwoLines();
    void aListThatIsALinkIsRefusedAndItsTargetUntouched();
    void aListThatIsAFifoWithAReaderIsRefused();
    void aListThatIsAFifoWithNoReaderIsRefusedAtOnce();

private:
    QString copy(const char *fixture, const QString &as);
    QTemporaryDir m_dir;
    QString m_work;
    QString m_scratch;
    QString m_list;
    int m_counter = 0;
};

void TagUndoKeptSyncTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    m_scratch = m_work + QStringLiteral("/scratch");
    m_list = m_work + QStringLiteral("/kept.jsonl"); // beside the scratch folder, as the shell has it
    QVERIFY(QDir().mkpath(m_work));
}

QString TagUndoKeptSyncTest::copy(const char *fixture, const QString &as)
{
    const QString target = m_work + QLatin1Char('/') + as;
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// UN-RECORD step 5, on the disk first: the kept picture file and the scratch folder are forced to
// the disk before the list line is, and the list before the writer is called.
void TagUndoKeptSyncTest::eachKeptPictureAndItsFolderAreOnTheDiskBeforeTheListAndTheWriter()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QCOMPARE(pictureCount(file), 1); // GEN: basic.m4a has one
    Watch watch;
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch.writer()).status), int(WriteResult::Status::Ok));
    undo.end();
    const QList<QJsonObject> said = lines(m_list);
    QCOMPARE(said.size(), 1);
    const QString picture
        = m_scratch + QLatin1Char('/') + said.first().value(QStringLiteral("picture")).toString();
    const qsizetype writer = watch.seen.indexOf(QStringLiteral("WRITER"));
    QVERIFY(writer >= 0);
    const qsizetype pictureAt = watch.at(picture);
    const qsizetype folderAt = watch.at(m_scratch);
    const qsizetype listAt = watch.at(m_list);
    const QString shown = watch.seen.join(QStringLiteral(" | "));
    QVERIFY2(pictureAt >= 0 && pictureAt < writer, qPrintable(shown));
    QVERIFY2(folderAt >= 0 && folderAt < writer, qPrintable(shown));
    QVERIFY2(listAt >= 0 && listAt < writer, qPrintable(shown));
    QVERIFY2(pictureAt < listAt && folderAt < listAt, qPrintable(shown));
    QCOMPARE(pictureCount(file), 0);
}

// UN-RECORD step 5, on the disk first: with no list, the picture and its folder are still forced
// before the writer is called.
void TagUndoKeptSyncTest::withNoListThePicturesAreStillOnTheDiskBeforeTheWriter()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    Watch watch;
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch.writer()).status), int(WriteResult::Status::Ok));
    undo.end();
    const QStringList pictures = QDir(m_scratch).entryList({ QStringLiteral("*.picture") }, QDir::Files);
    QCOMPARE(pictures.size(), 1);
    const qsizetype writer = watch.seen.indexOf(QStringLiteral("WRITER"));
    const QString shown = watch.seen.join(QStringLiteral(" | "));
    const qsizetype pictureAt = watch.at(m_scratch + QLatin1Char('/') + pictures.first());
    const qsizetype folderAt = watch.at(m_scratch);
    QVERIFY2(writer >= 0 && pictureAt >= 0 && pictureAt < writer, qPrintable(shown));
    QVERIFY2(folderAt >= 0 && folderAt < writer, qPrintable(shown));
}

// UN-RECORD step 5, the list is only appended to: two files of one step leave a line each.
void TagUndoKeptSyncTest::twoFilesInOneStepLeaveTwoLines()
{
    const QString one = copy("basic.m4a", QStringLiteral("one.m4a"));
    const QString two = copy("basic.flac", QStringLiteral("two.flac"));
    QCOMPARE(pictureCount(two), 1); // GEN: basic.flac has one
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(one, noPictures()).status), int(WriteResult::Status::Ok));
    QCOMPARE(int(undo.write(two, noPictures()).status), int(WriteResult::Status::Ok));
    undo.end();
    QStringList paths;
    for (const QJsonObject &line : lines(m_list))
        paths.append(line.value(QStringLiteral("path")).toString());
    QCOMPARE(paths, QStringList({ one, two }));
}

// UN-RECORD step 5, the list: one that is a link is not opened through it. The change is refused,
// the file keeps its cover, and what the link points to is as it was.
void TagUndoKeptSyncTest::aListThatIsALinkIsRefusedAndItsTargetUntouched()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    const QString elsewhere = m_work + QStringLiteral("/elsewhere.txt");
    {
        QFile target(elsewhere);
        QVERIFY(target.open(QIODevice::WriteOnly));
        target.write("not a list\n");
    }
    QVERIFY(QFile::link(elsewhere, m_list));
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(file, noPictures());
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QCOMPARE(pictureCount(file), 1);
    QCOMPARE(bytesOf(elsewhere), QByteArray("not a list\n"));
    QVERIFY(QFileInfo(m_list).isSymLink());
}

// UN-RECORD step 5, the list must be a plain file: a FIFO there, even one somebody reads, is
// refused; nothing is written into it and the file keeps its cover.
void TagUndoKeptSyncTest::aListThatIsAFifoWithAReaderIsRefused()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QCOMPARE(::mkfifo(QFile::encodeName(m_list).constData(), 0600), 0);
    const int reader = ::open(QFile::encodeName(m_list).constData(), O_RDONLY | O_NONBLOCK);
    QVERIFY(reader >= 0);
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(file, noPictures());
    undo.end();
    char byte = 0;
    const ssize_t got = ::read(reader, &byte, 1);
    ::close(reader);
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Failed));
    QVERIFY2(got <= 0, "something was written into the FIFO");
    QCOMPARE(pictureCount(file), 1);
}

// UN-RECORD step 5, the list is opened without waiting: a FIFO nobody reads is refused at once,
// never waited on. (If the change does wait, the test lets it go after the check by opening the
// FIFO to read, so that a failing run ends.)
void TagUndoKeptSyncTest::aListThatIsAFifoWithNoReaderIsRefusedAtOnce()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QCOMPARE(::mkfifo(QFile::encodeName(m_list).constData(), 0600), 0);
    std::atomic<bool> done { false };
    std::atomic<int> status { -1 };
    const QString scratch = m_scratch;
    const QString list = m_list;
    QThread *worker = QThread::create([&done, &status, file, scratch, list] {
        TagUndo undo(scratch);
        undo.setList(list);
        undo.begin(QStringLiteral("Remove Tags"));
        status = int(undo.write(file, noPictures()).status);
        undo.end();
        done = true;
    });
    worker->start();
    QElapsedTimer waited;
    waited.start();
    while (!done && waited.elapsed() < 3000)
        QThread::msleep(10);
    const bool atOnce = done;
    if (!done) {
        const int reader = ::open(QFile::encodeName(m_list).constData(), O_RDONLY | O_NONBLOCK);
        worker->wait(10000);
        if (reader >= 0)
            ::close(reader);
    }
    worker->wait(10000);
    delete worker;
    QVERIFY2(atOnce, "the change waited on a FIFO nobody reads");
    QCOMPARE(int(status), int(WriteResult::Status::Failed));
    QCOMPARE(pictureCount(file), 1);
}

QTEST_GUILESS_MAIN(TagUndoKeptSyncTest)
#include "tst_tagundo_keptsync.moc"
