// LOCKED ACCEPTANCE TEST (tag undo: a kept cover that cannot be forced to the disk is a cover that
// cannot be kept; the folders that hold a kept cover's name are forced too). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md, UN-RECORD step 5 ("On the disk first", "the list"). The
// review of fix-undo-a5b (2026-12-01):
//   1. no row made a forcing call fail, so dropping the check of any of them passed every test;
//   2. the folder the scratch folder is made in was never forced, so with no list a power cut
//      could leave the kept cover's file with no name that leads to it;
//   3. a cover file already there with the same bytes was used without being forced;
//   4. a list whose forcing fails keeps a line naming a cover that is then removed (the spec now
//      says a reader passes such a line over).
// The forcing calls go through the seam `undoIo().fsync`; this test watches it, names what each
// call forced by the descriptor's link in /proc/self/fd, and makes chosen calls fail with EIO.
//
// Every case works in a temporary folder, on copies of fixtures.
#include <QtTest>

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <cerrno>
#include <unistd.h>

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

QStringList picturesIn(const QString &folder)
{
    return QDir(folder).entryList({ QStringLiteral("*.picture") }, QDir::Files | QDir::Hidden);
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

// What the seam saw, in order: the canonical path of each descriptor forced, and `WRITER` where
// the writer was called. A call on a path that `fails` accepts gives -1 with EIO, and is not made.
struct Watch {
    QStringList seen;
    std::function<bool(const QString &)> fails = [](const QString &) { return false; };
    std::function<int(int)> before;
    Watch()
    {
        before = linuxbee::undoIo().fsync;
        linuxbee::undoIo().fsync = [this](int fd) {
            const QString path
                = QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd)))
                      .canonicalFilePath();
            seen.append(path);
            if (fails(path)) {
                errno = EIO;
                return -1;
            }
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
    qsizetype at(const QString &path) const { return seen.indexOf(QFileInfo(path).canonicalFilePath()); }
    QString shown() const { return seen.join(QStringLiteral(" | ")); }
};

} // namespace

class TagUndoWholeSyncTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aPictureThatCannotBeForcedIsNotKeptAndTheFileIsNotWritten();
    void aScratchFolderThatCannotBeForcedIsNotKeptAndTheFileIsNotWritten();
    void aListThatCannotBeForcedIsNotKeptAndItsLineNamesNoPicture();
    void theFolderTheScratchFolderIsMadeInIsForcedBeforeTheWriter();
    void aPictureAlreadyThereWithTheSameBytesIsForcedBeforeTheWriter();

private:
    QString copy(const char *fixture, const QString &as);
    void refusedWhenForcing(const std::function<bool(const QString &)> &fails, bool withList);
    QTemporaryDir m_dir;
    QString m_work;
    QString m_run;
    QString m_scratch;
    QString m_list;
    int m_counter = 0;
};

void TagUndoWholeSyncTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    // As the tools shell has it: a run folder, the scratch folder `pictures` and the list inside it.
    m_run = m_work + QStringLiteral("/run");
    m_scratch = m_run + QStringLiteral("/pictures");
    m_list = m_run + QStringLiteral("/kept.jsonl");
    QVERIFY(QDir().mkpath(m_run));
}

QString TagUndoWholeSyncTest::copy(const char *fixture, const QString &as)
{
    const QString target = m_work + QLatin1Char('/') + as;
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// One forcing call fails: the result is Failed with the spec's words, the writer is not called,
// the file keeps its cover, and the scratch folder keeps no picture.
void TagUndoWholeSyncTest::refusedWhenForcing(const std::function<bool(const QString &)> &fails, bool withList)
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QCOMPARE(pictureCount(file), 1); // GEN: basic.m4a has one
    Watch watch;
    watch.fails = fails;
    TagUndo undo(m_scratch);
    if (withList)
        undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult result = undo.write(file, noPictures(), watch.writer());
    undo.end();
    QVERIFY2(result.status == WriteResult::Status::Failed, qPrintable(watch.shown()));
    QCOMPARE(result.problems, QStringList { QStringLiteral("the earlier pictures could not be kept") });
    QVERIFY2(!watch.seen.contains(QStringLiteral("WRITER")), qPrintable(watch.shown()));
    QCOMPARE(pictureCount(file), 1);
    QCOMPARE(picturesIn(m_scratch), QStringList());
    QVERIFY(!undo.canUndo());
}

// UN-RECORD step 5: a picture file that cannot be forced is a picture that cannot be kept.
void TagUndoWholeSyncTest::aPictureThatCannotBeForcedIsNotKeptAndTheFileIsNotWritten()
{
    refusedWhenForcing([](const QString &path) { return path.endsWith(QStringLiteral(".picture")); }, true);
}

// UN-RECORD step 5: a scratch folder that cannot be forced is a picture that cannot be kept.
void TagUndoWholeSyncTest::aScratchFolderThatCannotBeForcedIsNotKeptAndTheFileIsNotWritten()
{
    const QString scratch = m_scratch;
    refusedWhenForcing([scratch](const QString &path) { return path == QFileInfo(scratch).canonicalFilePath(); }, true);
}

// UN-RECORD step 5, the list: a list that cannot be forced is a picture that cannot be kept. A line
// may stay in it; it names a cover that is not in the scratch folder, which a reader passes over.
void TagUndoWholeSyncTest::aListThatCannotBeForcedIsNotKeptAndItsLineNamesNoPicture()
{
    const QString list = m_list;
    refusedWhenForcing([list](const QString &path) { return path == QFileInfo(list).canonicalFilePath(); }, true);
    for (const QJsonObject &line : lines(m_list)) {
        const QString picture = line.value(QStringLiteral("picture")).toString();
        QVERIFY2(!QFileInfo::exists(m_scratch + QLatin1Char('/') + picture), qPrintable(picture));
    }
}

// UN-RECORD step 5, on the disk first: the scratch folder the undo makes has its name forced, by
// forcing the folder it is made in, before the writer is called. With no list, nothing else does.
void TagUndoWholeSyncTest::theFolderTheScratchFolderIsMadeInIsForcedBeforeTheWriter()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QVERIFY(!QFileInfo::exists(m_scratch));
    Watch watch;
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch.writer()).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(picturesIn(m_scratch).size(), 1);
    const qsizetype writer = watch.seen.indexOf(QStringLiteral("WRITER"));
    const qsizetype runAt = watch.at(m_run);
    QVERIFY2(writer >= 0 && runAt >= 0 && runAt < writer, qPrintable(watch.shown()));
}

// UN-RECORD step 5, on the disk first: a cover file that is there already with these very bytes
// (made by somebody else) is used, and forced like one the undo made, before the writer is called.
void TagUndoWholeSyncTest::aPictureAlreadyThereWithTheSameBytesIsForcedBeforeTheWriter()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    const QList<Picture> pictures = linuxbee::readTags(file).tags.pictures;
    QCOMPARE(pictures.size(), 1);
    const QByteArray bytes = pictures.first().data;
    QVERIFY(!bytes.isEmpty());
    const QString there = m_scratch + QLatin1Char('/')
        + QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".picture");
    QVERIFY(QDir().mkpath(m_scratch));
    {
        QFile out(there);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(bytes), bytes.size());
    }
    Watch watch;
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch.writer()).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(picturesIn(m_scratch).size(), 1);
    const qsizetype writer = watch.seen.indexOf(QStringLiteral("WRITER"));
    const qsizetype pictureAt = watch.at(there);
    QVERIFY2(writer >= 0 && pictureAt >= 0 && pictureAt < writer, qPrintable(watch.shown()));
    // It is somebody else's file: put back from, and left where it is.
    QVERIFY(undo.undo().failed.isEmpty());
    QCOMPARE(pictureCount(file), 1);
}

QTEST_GUILESS_MAIN(TagUndoWholeSyncTest)
#include "tst_tagundo_whole_sync.moc"
