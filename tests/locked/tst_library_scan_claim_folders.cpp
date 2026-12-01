// LOCKED ACCEPTANCE TEST (a moved file is claimed in each folder's own count, not once for every
// folder; fix-u2a). Written by the planner, not the builder. The builder makes these pass by
// changing src/, never by editing this file. A test believed to be wrong is reported, with the
// reason, and left alone.
//
// Expected values: docs/spec/library.md (L-UNPLUGGED rule 2). The review of fix-u1, R9: the claims
// an unknown file makes were shared across the library folders, so the first folder used the one
// file up and the second, whose tracks are alike, looked unplugged. Rule 2 counts each folder on
// its own: an unknown file may excuse one gone track in each. Two inboxes of two alike tracks
// each; one track moved into the main folder, the other three deleted. Each inbox then has one of
// two tracks with no file: not more than half, so neither looks unplugged, and what is gone is
// marked. LINUXBEE_FSTAB and LINUXBEE_MOUNTINFO name tables of this test's own. Every file is
// made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "library/library.h"

using namespace linuxbee;

namespace {

ScanOptions options()
{
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    return o;
}

QString told(const ScanReport &r)
{
    return QStringLiteral("added %1 followed %2 missing %3 unplugged[%4]")
        .arg(r.added.size())
        .arg(r.followed.size())
        .arg(r.nowMissing.size())
        .arg(r.unplugged.join(QLatin1Char(' ')));
}

// `count` copies of one fixture in `folder`, every one with the same time.
void alike(const QString &folder, int count)
{
    QDir().mkpath(folder);
    for (int n = 1; n <= count; ++n) {
        const QString path
            = QStringLiteral("%1/%2.mp3").arg(folder).arg(n, 2, 10, QLatin1Char('0'));
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        QFile file(path);
        if (!file.open(QIODevice::ReadWrite)
            || !file.setFileTime(QDateTime(QDate(2020, 1, 1), QTime(0, 0), QTimeZone::UTC),
                QFileDevice::FileModificationTime))
            QTest::qFail("could not set a fixture's time", __FILE__, __LINE__);
    }
}

// One file of another kind and time in `folder`.
void other(const QString &folder)
{
    QDir().mkpath(folder);
    const QString path = folder + QStringLiteral("/other.flac");
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), path))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
}

QStringList filesIn(const QString &folder)
{
    QStringList out;
    for (const QFileInfo &info : QDir(folder).entryInfoList(QDir::Files, QDir::Name))
        out.append(info.absoluteFilePath());
    return out;
}

}

class LibraryScanClaimFoldersTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void eachFolderCountsTheMovedFileOnItsOwn();

private:
    QTemporaryDir m_dir;
    int m_round = 0;
    QString m_main, m_inbox, m_second;
    std::unique_ptr<Library> m_library;
    void moveAndRemove(int moved, int removed)
    {
        const QStringList files = filesIn(m_inbox);
        QVERIFY(files.size() >= moved + removed);
        QDir().mkpath(m_main + QStringLiteral("/in"));
        for (int n = 0; n < moved; ++n)
            QVERIFY(QFile::rename(
                files.at(n), m_main + QStringLiteral("/in/") + QFileInfo(files.at(n)).fileName()));
        for (int n = moved; n < moved + removed; ++n)
            QVERIFY(QFile::remove(files.at(n)));
        QCOMPARE(filesIn(m_inbox), QStringList());
    }
};

void LibraryScanClaimFoldersTest::init()
{
    QVERIFY(m_dir.isValid());
    const QString round = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round); // a folder of each row's own
    m_main = round + QStringLiteral("/music/main");
    m_inbox = round + QStringLiteral("/music/inbox");
    m_second = round + QStringLiteral("/music/second");
    QVERIFY(QDir().mkpath(round));
    QFile fstab(round + QStringLiteral("/fstab"));
    QVERIFY(fstab.open(QIODevice::WriteOnly));
    fstab.close();
    QFile mountinfo(round + QStringLiteral("/mountinfo"));
    QVERIFY(mountinfo.open(QIODevice::WriteOnly));
    mountinfo.write("22 1 0:21 / / rw,relatime shared:1 - btrfs /dev/sda1 rw\n");
    mountinfo.close();
    qputenv("LINUXBEE_FSTAB", QFile::encodeName(round + QStringLiteral("/fstab")));
    qputenv("LINUXBEE_MOUNTINFO", QFile::encodeName(round + QStringLiteral("/mountinfo")));
    m_library = Library::open(round + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void LibraryScanClaimFoldersTest::cleanup()
{
    m_library.reset();
    qunsetenv("LINUXBEE_FSTAB");
    qunsetenv("LINUXBEE_MOUNTINFO");
}

void LibraryScanClaimFoldersTest::eachFolderCountsTheMovedFileOnItsOwn()
{
    other(m_main);
    alike(m_inbox, 2);
    alike(m_second, 2);
    QCOMPARE(m_library->scan({ m_main, m_inbox, m_second }, options()).added.size(), 5);
    moveAndRemove(1, 1); // the inbox: one moved into the main folder, one deleted
    for (const QString &file : filesIn(m_second))
        QVERIFY(QFile::remove(file));
    const ScanReport r = m_library->scan({ m_main, m_inbox, m_second }, options());
    QVERIFY2(r.unplugged.isEmpty() && r.nowMissing.size() == 4, qPrintable(told(r)));
}

QTEST_GUILESS_MAIN(LibraryScanClaimFoldersTest)
#include "tst_library_scan_claim_folders.moc"
