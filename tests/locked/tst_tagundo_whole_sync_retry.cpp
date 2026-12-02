// LOCKED ACCEPTANCE TEST (tag undo: a forcing that failed is tried again, and a failed forcing of a
// cover already there refuses). Written by the reviewer of fix-undo-whole-a and the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md, UN-RECORD step 5 ("On the disk first"). The review of
// fix-undo-whole-a (2026-12-01):
//   D1. The run folder was forced only in the call that made `pictures/`. When that forcing
//       failed, the write was refused (right), but `pictures/` stayed, and every later write found
//       it and called the writer with the run folder never forced.
//   R4, R5. A cover already there with the same bytes: dropping the forcing of `pictures/`, or
//       ignoring a failed forcing, passed every locked row.
// The forcing calls go through the seam `undoIo().fsync`; this test watches it by the
// descriptor's link in /proc/self/fd and makes chosen calls fail with EIO.
//
// Every case works in a temporary folder, on copies of fixtures.
#include <QtTest>

#include <QCryptographicHash>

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

// What the seam saw, in order: each forced descriptor's canonical path (with ` EIO` when it was
// made to fail), and `WRITER` where the writer was called. `fails(path, n)` is asked with the
// number of calls on that path so far, this one included.
struct Watch {
    QStringList seen;
    QHash<QString, int> calls;
    std::function<bool(const QString &, int)> fails = [](const QString &, int) { return false; };
    std::function<int(int)> before;
    Watch()
    {
        before = linuxbee::undoIo().fsync;
        linuxbee::undoIo().fsync = [this](int fd) {
            const QString path
                = QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd)))
                      .canonicalFilePath();
            const int n = ++calls[path];
            if (fails(path, n)) {
                seen.append(path + QStringLiteral(" EIO"));
                errno = EIO;
                return -1;
            }
            seen.append(path);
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
    QString shown() const { return seen.join(QStringLiteral(" | ")); }
};

} // namespace

class TagUndoWholeSyncRetryTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aRunFolderWhoseForcingFailedIsForcedBeforeTheNextWriter();
    void aCoverAlreadyThereHasItsFolderForcedBeforeTheWriter();
    void aCoverAlreadyThereThatCannotBeForcedIsNotUsed_data();
    void aCoverAlreadyThereThatCannotBeForcedIsNotUsed();

private:
    QString copy(const QString &as);
    QString placeTheSameCover(const QString &file);
    QTemporaryDir m_dir;
    QString m_work;
    QString m_run;
    QString m_scratch;
    int m_counter = 0;
};

void TagUndoWholeSyncRetryTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    m_run = m_work + QStringLiteral("/run");
    m_scratch = m_run + QStringLiteral("/pictures");
    QVERIFY(QDir().mkpath(m_run));
}

QString TagUndoWholeSyncRetryTest::copy(const QString &as)
{
    const QString target = m_work + QLatin1Char('/') + as;
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.m4a"), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// Puts, in the scratch folder, a file with the bytes of `file`'s cover under the name the undo
// gives them, as somebody else would. Returns its path.
QString TagUndoWholeSyncRetryTest::placeTheSameCover(const QString &file)
{
    const QList<Picture> pictures = linuxbee::readTags(file).tags.pictures;
    if (pictures.size() != 1)
        return { };
    const QByteArray bytes = pictures.first().data;
    const QString there = m_scratch + QLatin1Char('/')
        + QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".picture");
    QDir().mkpath(m_scratch);
    QFile out(there);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size())
        return { };
    return there;
}

// D1: the first forcing of the run folder fails, so the first write is refused with no writer
// call. The second write forces the run folder again, before its writer.
void TagUndoWholeSyncRetryTest::aRunFolderWhoseForcingFailedIsForcedBeforeTheNextWriter()
{
    const QString a = copy(QStringLiteral("a.m4a"));
    const QString b = copy(QStringLiteral("b.m4a"));
    const QString run = QFileInfo(m_run).canonicalFilePath();
    Watch watch;
    watch.fails = [run](const QString &path, int n) { return path == run && n == 1; };
    TagUndo undo(m_scratch); // no list: only the forcing of the run folder puts pictures/ on the disk
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult first = undo.write(a, noPictures(), watch.writer());
    const qsizetype afterFirst = watch.seen.size();
    const WriteResult second = undo.write(b, noPictures(), watch.writer());
    undo.end();
    QVERIFY2(first.status == WriteResult::Status::Failed, qPrintable(watch.shown()));
    QVERIFY2(!watch.seen.mid(0, afterFirst).contains(QStringLiteral("WRITER")), qPrintable(watch.shown()));
    QCOMPARE(pictureCount(a), 1);
    QVERIFY2(second.status == WriteResult::Status::Ok, qPrintable(watch.shown()));
    const QStringList tail = watch.seen.mid(afterFirst);
    const qsizetype writer = tail.indexOf(QStringLiteral("WRITER"));
    const qsizetype forced = tail.indexOf(run);
    QVERIFY2(writer >= 0 && forced >= 0 && forced < writer, qPrintable(watch.shown()));
    QCOMPARE(pictureCount(b), 0);
}

// R4: a cover already there with the same bytes has the folder that names it forced before the
// writer, as one the undo made.
void TagUndoWholeSyncRetryTest::aCoverAlreadyThereHasItsFolderForcedBeforeTheWriter()
{
    const QString file = copy(QStringLiteral("b.m4a"));
    const QString there = placeTheSameCover(file);
    QVERIFY(!there.isEmpty());
    const QString scratch = QFileInfo(m_scratch).canonicalFilePath();
    Watch watch;
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch.writer()).status), int(WriteResult::Status::Ok));
    undo.end();
    const qsizetype writer = watch.seen.indexOf(QStringLiteral("WRITER"));
    const qsizetype picture = watch.seen.indexOf(QFileInfo(there).canonicalFilePath());
    const qsizetype folder = watch.seen.lastIndexOf(scratch, writer);
    QVERIFY2(writer >= 0 && picture >= 0 && picture < writer, qPrintable(watch.shown()));
    QVERIFY2(folder > picture && folder < writer, qPrintable(watch.shown()));
}

void TagUndoWholeSyncRetryTest::aCoverAlreadyThereThatCannotBeForcedIsNotUsed_data()
{
    QTest::addColumn<bool>("theFolder");
    QTest::newRow("the cover's file") << false;
    QTest::newRow("the folder that names it") << true;
}

// R5: a cover already there whose file, or whose folder, cannot be forced is a cover that cannot
// be kept: Failed, the writer not called, the music file keeps its cover, and the file that was
// there is left as it was (it is somebody else's).
void TagUndoWholeSyncRetryTest::aCoverAlreadyThereThatCannotBeForcedIsNotUsed()
{
    QFETCH(bool, theFolder);
    const QString file = copy(QStringLiteral("b.m4a"));
    const QString there = placeTheSameCover(file);
    QVERIFY(!there.isEmpty());
    const QString target = theFolder ? QFileInfo(m_scratch).canonicalFilePath() : QFileInfo(there).canonicalFilePath();
    Watch watch;
    watch.fails = [target](const QString &path, int) { return path == target; };
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult result = undo.write(file, noPictures(), watch.writer());
    undo.end();
    QVERIFY2(result.status == WriteResult::Status::Failed, qPrintable(watch.shown()));
    QCOMPARE(result.problems, QStringList { QStringLiteral("the earlier pictures could not be kept") });
    QVERIFY2(!watch.seen.contains(QStringLiteral("WRITER")), qPrintable(watch.shown()));
    QCOMPARE(pictureCount(file), 1);
    QVERIFY(QFileInfo::exists(there));
}

QTEST_GUILESS_MAIN(TagUndoWholeSyncRetryTest)
#include "tst_tagundo_whole_sync_retry.moc"
