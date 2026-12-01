// LOCKED ACCEPTANCE TEST (both cleaners' unlinks go through ScratchIo; fix-h2a2e). Written by the
// reviewer, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (NM-SCRATCH-HOLD, NM-SCRATCH-IO) and library.md
// (L-LEFTOVERS). The review of fix-h2a2a, faults R and R2: `removeIfFree`'s unlink and the scan
// sweep's own unlink could go round the seam and no test saw it. The first three rows are the
// reviewer's (`logs/review-h2a2a-probes/probes/tst_rvseam.cpp`). Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>

#include <unistd.h>

#include "files/names.h"
#include "library/library.h"

using namespace linuxbee;

namespace {

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// The seam's unlink and flock for as long as the object lives; the defaults come back after.
struct Seam {
    std::function<int(const char *)> unlink = scratchIo().unlink;
    std::function<int(int, int)> flock = scratchIo().flock;
    ~Seam()
    {
        scratchIo().unlink = unlink;
        scratchIo().flock = flock;
    }
};

ScanOptions options()
{
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    return o;
}

}

class ScratchUnlinkSeamTest : public QObject {
    Q_OBJECT
private slots:
    void init() { qputenv("LINUXBEE_LEFTOVER_AGE", "0"); }
    void cleanup() { qunsetenv("LINUXBEE_LEFTOVER_AGE"); }
    void removeIfFreeUnlinksThroughTheSeam();
    void removeIfFreeLeavesWhatTheSeamRefuses();
    void removeIfFreeUnderNoLocksAsksNoUnlink();
    void theSweepUnlinksThroughTheSeam();
    void theSweepLeavesWhatTheSeamRefuses();
};

void ScratchUnlinkSeamTest::removeIfFreeUnlinksThroughTheSeam()
{
    QTemporaryDir dir;
    const QString leftover = dir.path() + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    const Seam seam;
    QStringList asked;
    scratchIo().unlink = [&asked](const char *path) {
        asked << QFile::decodeName(path);
        return ::unlink(path);
    };
    QVERIFY(removeIfFree(leftover));
    QCOMPARE(asked, QStringList({ leftover }));
    QVERIFY(!QFileInfo::exists(leftover));
}

void ScratchUnlinkSeamTest::removeIfFreeLeavesWhatTheSeamRefuses()
{
    QTemporaryDir dir;
    const QString leftover = dir.path() + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    const Seam seam;
    int calls = 0;
    scratchIo().unlink = [&calls](const char *) {
        ++calls;
        errno = EPERM;
        return -1;
    };
    QVERIFY(!removeIfFree(leftover));
    QCOMPARE(calls, 1);
    QVERIFY(QFileInfo::exists(leftover));
}

void ScratchUnlinkSeamTest::removeIfFreeUnderNoLocksAsksNoUnlink()
{
    QTemporaryDir dir;
    const QString leftover = dir.path() + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    const Seam seam;
    int calls = 0;
    scratchIo().unlink = [&calls](const char *path) {
        ++calls;
        return ::unlink(path);
    };
    scratchIo().flock = [](int, int) {
        errno = ENOLCK;
        return -1;
    };
    QVERIFY(!removeIfFree(leftover));
    QCOMPARE(calls, 0);
    QVERIFY(QFileInfo::exists(leftover));
}

void ScratchUnlinkSeamTest::theSweepUnlinksThroughTheSeam()
{
    // L-LEFTOVERS (R2): the scan's own removal of a half-made file is the seam's unlink.
    QTemporaryDir dir;
    const QString music = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music");
    const QString leftover = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    std::unique_ptr<Library> library = Library::open(dir.path() + QStringLiteral("/library.db"));
    QVERIFY(library);
    const Seam seam;
    QStringList asked;
    scratchIo().unlink = [&asked](const char *path) {
        asked << QFile::decodeName(path);
        return ::unlink(path);
    };
    const ScanReport r = library->scan({ music }, options());
    QCOMPARE(asked, QStringList({ leftover }));
    QCOMPARE(r.leftoversRemoved, QStringList({ leftover }));
    QVERIFY(!QFileInfo::exists(leftover));
}

void ScratchUnlinkSeamTest::theSweepLeavesWhatTheSeamRefuses()
{
    // A removal that fails is not said as one: the file stays and is not in leftoversRemoved.
    QTemporaryDir dir;
    const QString music = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/music");
    const QString leftover = music + QStringLiteral("/.lbpart-abc123-x.mp3");
    QVERIFY(put(leftover, "half"));
    std::unique_ptr<Library> library = Library::open(dir.path() + QStringLiteral("/library.db"));
    QVERIFY(library);
    const Seam seam;
    int calls = 0;
    scratchIo().unlink = [&calls](const char *) {
        ++calls;
        errno = EPERM;
        return -1;
    };
    const ScanReport r = library->scan({ music }, options());
    QCOMPARE(calls, 1);
    QCOMPARE(r.leftoversRemoved, QStringList());
    QVERIFY(QFileInfo::exists(leftover));
}

QTEST_GUILESS_MAIN(ScratchUnlinkSeamTest)
#include "tst_scratch_unlink_seam.moc"
