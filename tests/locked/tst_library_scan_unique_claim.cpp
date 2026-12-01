// LOCKED ACCEPTANCE TEST (a moved file excuses one gone track, not every track like it; fix-u1).
// Written by the reviewer, not the builder. The builder makes these pass by changing src/, never
// by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-UNPLUGGED rule 2, L-FOLLOW). The re-review of M-1b,
// N-2: rule 2's "moved" test asked whether a file of the same size and time exists, so one moved
// file excused every gone track of that size and time. Each unknown file now excuses one gone
// track (a unique claim, as L-FOLLOW's one to one). Here the inbox's tracks are copies of one
// fixture with one time, so they are alike in size and time. A folder rule 2 calls unplugged is
// followed into by no file (L-UNPLUGGED), so the moved one is not followed there. LINUXBEE_FSTAB
// and LINUXBEE_MOUNTINFO name tables of this test's own. Every file is made here.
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

class LibraryScanUniqueClaimTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void oneMovedThreeDeletedIsUnplugged();
    void twoMovedTwoDeletedIsNot();

private:
    QTemporaryDir m_dir;
    int m_round = 0;
    QString m_main, m_inbox;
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

void LibraryScanUniqueClaimTest::init()
{
    QVERIFY(m_dir.isValid());
    const QString round = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round); // a folder of each row's own
    m_main = round + QStringLiteral("/music/main");
    m_inbox = round + QStringLiteral("/music/inbox");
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

void LibraryScanUniqueClaimTest::cleanup()
{
    m_library.reset();
    qunsetenv("LINUXBEE_FSTAB");
    qunsetenv("LINUXBEE_MOUNTINFO");
}

void LibraryScanUniqueClaimTest::oneMovedThreeDeletedIsUnplugged()
{
    // N-2: four alike tracks; one moved into the other library folder, three deleted. The moved
    // file excuses one gone track, so three of four have no file: more than half, and the inbox
    // holds no music. It looks unplugged: none of its tracks is marked, and none is followed.
    other(m_main);
    alike(m_inbox, 4);
    QCOMPARE(m_library->scan({ m_main, m_inbox }, options()).added.size(), 5);
    moveAndRemove(1, 3);
    const ScanReport r = m_library->scan({ m_main, m_inbox }, options());
    QVERIFY2(
        r.unplugged == QStringList({ m_inbox }) && r.nowMissing.isEmpty() && r.followed.isEmpty(),
        qPrintable(told(r)));
}

void LibraryScanUniqueClaimTest::twoMovedTwoDeletedIsNot()
{
    // Two moved excuse two: two of four have no file, not more than half. Not unplugged; what is
    // gone is marked as before.
    other(m_main);
    alike(m_inbox, 4);
    QCOMPARE(m_library->scan({ m_main, m_inbox }, options()).added.size(), 5);
    moveAndRemove(2, 2);
    const ScanReport r = m_library->scan({ m_main, m_inbox }, options());
    QVERIFY2(r.unplugged.isEmpty() && !r.nowMissing.isEmpty(), qPrintable(told(r)));
}

QTEST_GUILESS_MAIN(LibraryScanUniqueClaimTest)
#include "tst_library_scan_unique_claim.moc"
