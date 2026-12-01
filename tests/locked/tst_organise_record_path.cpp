// LOCKED ACCEPTANCE TEST (the trash record's Path loses only the waiting folder that holds the
// file; a record that cannot be rewritten is said; the spare is held; fix-h2a2b). Written by the
// reviewer, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/organise.md (O-REPLACED, O-RECORD) and tag-safe-save.md
// (NM-SCRATCH-HOLD). H2b's review, notes 1, 5 and 6a. `rewriteRecordPath(inTrash, waitingName)`
// rewrites the record of the file at `inTrash` in a trash; here the trash is a folder this test
// makes. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/file.h>
#include <sys/stat.h>

#include "files/names.h"
#include "organise/trashrecord.h"

using namespace linuxbee;

namespace {

const QByteArray kWaiting = QByteArrayLiteral(".linuxbee-replaced-1");
const QByteArray kDate = QByteArrayLiteral("DeletionDate=2026-11-13T12:00:00\n");

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArrayLiteral("<cannot open>");
}

}

class OrganiseRecordPathTest : public QObject {
    Q_OBJECT
private slots:
    void onlyTheLastFolder_data();
    void onlyTheLastFolder();
    void aRecordIsRewrittenWithItsSpareHeld();
    void aRecordWithNoPathIsLeftAndSaid();
    void aRecordWhosePathHasNoWaitingFolderIsLeftAndSaid();
};

void OrganiseRecordPathTest::onlyTheLastFolder_data()
{
    QTest::addColumn<QByteArray>("record");
    QTest::addColumn<QByteArray>("want");
    // Note 1: an ancestor folder of the same name stays.
    QTest::newRow("an ancestor of the same name")
        << "[Trash Info]\nPath=/m/.linuxbee-replaced-1/al/.linuxbee-replaced-1/x.mp3\n" + kDate
        << "[Trash Info]\nPath=/m/.linuxbee-replaced-1/al/x.mp3\n" + kDate;
    QTest::newRow("an ancestor of the same name, at the top of a disk")
        << "[Trash Info]\nPath=.linuxbee-replaced-1/al/.linuxbee-replaced-1/x.mp3\n" + kDate
        << "[Trash Info]\nPath=.linuxbee-replaced-1/al/x.mp3\n" + kDate;
    QTest::newRow("at the top of a disk") << "[Trash Info]\nPath=.linuxbee-replaced-1/x.mp3\n"
            + kDate << "[Trash Info]\nPath=x.mp3\n" + kDate;
    // The name as an inner folder only: nothing is taken out.
    QTest::newRow("an inner folder only") << "[Trash Info]\nPath=/m/.linuxbee-replaced-1/al/x.mp3\n"
            + kDate << "[Trash Info]\nPath=/m/.linuxbee-replaced-1/al/x.mp3\n" + kDate;
    QTest::newRow("a file of that name") << "[Trash Info]\nPath=/m/al/.linuxbee-replaced-1\n"
            + kDate << "[Trash Info]\nPath=/m/al/.linuxbee-replaced-1\n" + kDate;
}

void OrganiseRecordPathTest::onlyTheLastFolder()
{
    QFETCH(QByteArray, record);
    QFETCH(QByteArray, want);
    QCOMPARE(organise::recordWithTargetPath(record, kWaiting), want);
}

void OrganiseRecordPathTest::aRecordIsRewrittenWithItsSpareHeld()
{
    // O-RECORD: the spare under `.lbrec-` is held from its making to its rename (NM-SCRATCH-HOLD),
    // and nothing else is left in `info`.
    QTemporaryDir dir;
    const QString trash = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/Trash");
    QVERIFY(put(trash + QStringLiteral("/files/x.mp3"), "the old one"));
    const QString record = trash + QStringLiteral("/info/x.mp3.trashinfo");
    QVERIFY(put(record, "[Trash Info]\nPath=/m/out/.linuxbee-replaced-1/x.mp3\n" + kDate));
    // The file held is the one that becomes the record (Qt may make the spare with no name first,
    // O_TMPFILE, and name it later; the hold is on the file either way).
    QList<ino_t> asked;
    const std::function<int(int, int)> saved = scratchIo().flock;
    scratchIo().flock = [&](int fd, int operation) {
        struct stat info { };
        if ((operation & LOCK_EX) && ::fstat(fd, &info) == 0)
            asked.append(info.st_ino);
        return ::flock(fd, operation);
    };
    const bool done = organise::rewriteRecordPath(
        trash + QStringLiteral("/files/x.mp3"), QString::fromLatin1(kWaiting));
    scratchIo().flock = saved;
    QVERIFY(done);
    QCOMPARE(bytesOf(record), "[Trash Info]\nPath=/m/out/x.mp3\n" + kDate);
    struct stat now { };
    QVERIFY(::stat(QFile::encodeName(record).constData(), &now) == 0);
    QCOMPARE(asked, QList<ino_t>({ now.st_ino }));
    QCOMPARE(QDir(trash + QStringLiteral("/info"))
                 .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
        QStringList({ QStringLiteral("x.mp3.trashinfo") }));
}

void OrganiseRecordPathTest::aRecordWithNoPathIsLeftAndSaid()
{
    // Note 6a: no Path line is no success; the record is left as it is.
    QTemporaryDir dir;
    const QString trash = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/Trash");
    QVERIFY(put(trash + QStringLiteral("/files/x.mp3"), "the old one"));
    const QString record = trash + QStringLiteral("/info/x.mp3.trashinfo");
    QVERIFY(put(record, "[Trash Info]\n" + kDate));
    QVERIFY(!organise::rewriteRecordPath(
        trash + QStringLiteral("/files/x.mp3"), QString::fromLatin1(kWaiting)));
    QCOMPARE(bytesOf(record), "[Trash Info]\n" + kDate);
    QCOMPARE(QDir(trash + QStringLiteral("/info"))
                 .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
        QStringList({ QStringLiteral("x.mp3.trashinfo") }));
}

void OrganiseRecordPathTest::aRecordWhosePathHasNoWaitingFolderIsLeftAndSaid()
{
    QTemporaryDir dir;
    const QString trash = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/Trash");
    QVERIFY(put(trash + QStringLiteral("/files/x.mp3"), "the old one"));
    const QString record = trash + QStringLiteral("/info/x.mp3.trashinfo");
    QVERIFY(put(record, "[Trash Info]\nPath=/m/out/x.mp3\n" + kDate));
    QVERIFY(!organise::rewriteRecordPath(
        trash + QStringLiteral("/files/x.mp3"), QString::fromLatin1(kWaiting)));
    QCOMPARE(bytesOf(record), "[Trash Info]\nPath=/m/out/x.mp3\n" + kDate);
}

QTEST_GUILESS_MAIN(OrganiseRecordPathTest)
#include "tst_organise_record_path.moc"
