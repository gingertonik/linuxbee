// LOCKED ACCEPTANCE TEST (KEEP-MODE: a save keeps the file's setuid, setgid and sticky bits). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (WS-KEEP). The review of SAFE-COPY-2, item 2: a 4755 or
// 2775 file was 0755 or 0775 after a save on main too. WS-KEEP set the full mode and then gave the copy
// its owner, and an unprivileged change of owner, even to the same one, clears setuid and setgid.
// Every file is a copy in a folder of the test's own; the files are the user's own.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/stat.h>

#include "tags/tagwriter.h"

using namespace linuxbee;

namespace {

mode_t modeOf(const QString &path)
{
    struct stat info { };
    return ::stat(QFile::encodeName(path).constData(), &info) == 0 ? (info.st_mode & 07777) : mode_t(0);
}

QString octal(mode_t mode)
{
    return QStringLiteral("0%1").arg(uint(mode), 4, 8, QLatin1Char('0'));
}

}

class TagSaveKeepModeTest : public QObject {
    Q_OBJECT
private slots:
    void theSpecialBitsAreKept_data();
    void theSpecialBitsAreKept();

private:
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagSaveKeepModeTest::theSpecialBitsAreKept_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("setuid 4755") << 04755;
    QTest::newRow("setgid 2775") << 02775;
    QTest::newRow("both and sticky 7755") << 07755;
    QTest::newRow("plain 0640") << 0640;
    QTest::newRow("plain 0600") << 0600;
}

void TagSaveKeepModeTest::theSpecialBitsAreKept()
{
    QFETCH(int, mode);
    QVERIFY(m_dir.isValid());
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    const QString path = folder + QStringLiteral("/a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QVERIFY(::chmod(QFile::encodeName(path).constData(), mode_t(mode)) == 0);
    QCOMPARE(octal(modeOf(path)), octal(mode_t(mode))); // the system took the bits as asked
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    const WriteResult result = writeTags(path, change);
    QCOMPARE(int(result.status), int(WriteResult::Status::Ok));
    QCOMPARE(octal(modeOf(path)), octal(mode_t(mode)));
}

QTEST_MAIN(TagSaveKeepModeTest)
#include "tst_tagsave_keep_mode.moc"
