// LOCKED ACCEPTANCE TEST (a trash at a disk's top that another user owns is not tidied; a trash
// with no `files` is not judged; fix-h2a2e). Written by the reviewer, not the builder. The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/delete-files.md (FD-TIDY, FD-TIDY-ROOT). The review of fix-h2a2b,
// item 2: the owner checks held by no test, since a normal user cannot make a folder another user
// owns. In a user namespace with the user's subordinate ids mapped (`unshare --map-auto
// --map-root-user`), this user is uid 0 and can give a folder to uid 1. The owner rows run there:
// this test starts itself under `unshare` with LINUXBEE_OWNER_ROWS=1, and the outer run passes
// when that run does. Where `unshare` cannot map ids (no /etc/subuid, no newuidmap, namespaces
// off), the owner rows are skipped and say why. LINUXBEE_LEFTOVER_AGE is 0. Every file is made
// here.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/stat.h>
#include <unistd.h>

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

// A trash at `root`: its two folders, and a record there with no file.
bool orphanIn(const QString &root)
{
    return QDir().mkpath(root + QStringLiteral("/files"))
        && put(root + QStringLiteral("/info/orphan.mp3.trashinfo"),
            "[Trash Info]\nPath=/x/orphan.mp3\n");
}

bool giveTo(const QString &path, uid_t uid)
{
    return ::chown(QFile::encodeName(path).constData(), uid, gid_t(-1)) == 0;
}

bool inTheNamespace()
{
    return qEnvironmentVariable("LINUXBEE_OWNER_ROWS") == QLatin1String("1");
}

}

class TrashTidyOwnerTest : public QObject {
    Q_OBJECT
private slots:
    void init() { qputenv("LINUXBEE_LEFTOVER_AGE", "0"); }
    void aTrashWithNoFilesIsNotJudged();
    void theOwnerRowsUnderMappedIds();
    void anOwnTrashAnotherOwnsIsNotTidied();
    void aSharedTrashFolderAnotherOwnsIsNotTidied();
};

void TrashTidyOwnerTest::aTrashWithNoFilesIsNotJudged()
{
    // FD-TIDY (the review of fix-h2b, R3): with no `files`, a record cannot be said to have no
    // file, so nothing in `info` is judged.
    if (inTheNamespace())
        return;
    QTemporaryDir dir;
    const QString home = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/Trash");
    QVERIFY(put(home + QStringLiteral("/info/orphan.mp3.trashinfo"), "[Trash Info]\nPath=/x\n"));
    const TrashTidy t = tidyTrashesAt(home, QString());
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(home + QStringLiteral("/info/orphan.mp3.trashinfo")));
}

void TrashTidyOwnerTest::theOwnerRowsUnderMappedIds()
{
    // The outer run: start this test under `unshare` for the two owner rows.
    if (inTheNamespace())
        return;
    QProcess can;
    QTemporaryDir dir;
    const QString sample = dir.path() + QStringLiteral("/sample");
    QVERIFY(QDir().mkpath(sample));
    can.start(QStringLiteral("unshare"),
        { QStringLiteral("--map-auto"), QStringLiteral("--map-root-user"), QStringLiteral("--"),
            QStringLiteral("chown"), QStringLiteral("1"), sample });
    if (!can.waitForFinished(30000) || can.exitStatus() != QProcess::NormalExit
        || can.exitCode() != 0)
        QSKIP("unshare cannot map ids here (no /etc/subuid, no newuidmap, or namespaces off); "
              "the owner rows were not run");
    QProcess rows;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LINUXBEE_OWNER_ROWS"), QStringLiteral("1"));
    rows.setProcessEnvironment(env);
    rows.setProcessChannelMode(QProcess::MergedChannels);
    rows.start(QStringLiteral("unshare"),
        { QStringLiteral("--map-auto"), QStringLiteral("--map-root-user"), QStringLiteral("--"),
            QCoreApplication::applicationFilePath(),
            QStringLiteral("anOwnTrashAnotherOwnsIsNotTidied"),
            QStringLiteral("aSharedTrashFolderAnotherOwnsIsNotTidied") });
    QVERIFY(rows.waitForFinished(60000));
    const QByteArray said = rows.readAll();
    QVERIFY2(rows.exitStatus() == QProcess::NormalExit && rows.exitCode() == 0, said.constData());
    QVERIFY2(said.contains("Totals: 4 passed, 0 failed"), said.constData());
}

void TrashTidyOwnerTest::anOwnTrashAnotherOwnsIsNotTidied()
{
    // FD-TIDY-ROOT: `.Trash-$uid` must be the user's own. Run in the namespace only.
    if (!inTheNamespace())
        return;
    QCOMPARE(::getuid(), uid_t(0));
    QTemporaryDir dir;
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString home = base + QStringLiteral("/data/Trash");
    QVERIFY(QDir().mkpath(home + QStringLiteral("/files")));
    const QString top = base + QStringLiteral("/top");
    const QString own = top + QStringLiteral("/.Trash-0");
    QVERIFY(orphanIn(own));
    QVERIFY(giveTo(own, 1));
    TrashTidy t = tidyTrashesAt(home, top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(own + QStringLiteral("/info/orphan.mp3.trashinfo")));
    // And given back to the user, it is tidied.
    QVERIFY(giveTo(own, 0));
    t = tidyTrashesAt(home, top);
    QCOMPARE(t.removedRecords, 1);
}

void TrashTidyOwnerTest::aSharedTrashFolderAnotherOwnsIsNotTidied()
{
    // FD-TIDY-ROOT: `.Trash/$uid` must be the user's own. Run in the namespace only.
    if (!inTheNamespace())
        return;
    QTemporaryDir dir;
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString home = base + QStringLiteral("/data/Trash");
    QVERIFY(QDir().mkpath(home + QStringLiteral("/files")));
    const QString top = base + QStringLiteral("/top");
    const QString shared = top + QStringLiteral("/.Trash");
    QVERIFY(QDir().mkpath(shared));
    QVERIFY(::chmod(QFile::encodeName(shared).constData(), 01777) == 0);
    const QString mine = shared + QStringLiteral("/0");
    QVERIFY(orphanIn(mine));
    QVERIFY(giveTo(mine, 1));
    TrashTidy t = tidyTrashesAt(home, top);
    QCOMPARE(t.removedRecords, 0);
    QVERIFY(there(mine + QStringLiteral("/info/orphan.mp3.trashinfo")));
    QVERIFY(giveTo(mine, 0));
    t = tidyTrashesAt(home, top);
    QCOMPARE(t.removedRecords, 1);
}

QTEST_GUILESS_MAIN(TrashTidyOwnerTest)
#include "tst_trash_tidy_owner.moc"
