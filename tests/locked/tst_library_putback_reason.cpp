// LOCKED ACCEPTANCE TEST (a set-aside file not given its name back for another reason than a
// taken name says the reason; a name that is not UTF-8 is put back by its bytes; fix-u1). Written
// by the reviewer, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-SETASIDE). The review of H1, N1: every failure to put
// back was said as "a file has its name now", and a name that is not UTF-8 failed its hold and
// was passed over without a word (its path, read as text, names nothing). A folder of mode 0555
// refuses the move (a user who can write it anyway, root, skips that row). Every file is made
// here, by its bytes; LINUXBEE_LEFTOVER_AGE is 0.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "library/library.h"

// 2g (NM-SHOWN): a path is said as shownPath of its bytes.

using namespace linuxbee;

namespace {

ScanOptions options()
{
    ScanOptions o;
    o.category = QStringLiteral("Music");
    o.now = QDateTime(QDate(2026, 11, 13), QTime(12, 0), QTimeZone::UTC);
    return o;
}

bool makeFile(const QByteArray &path, const QByteArray &bytes)
{
    const int fd = ::open(path.constData(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0)
        return false;
    const bool wrote = ::write(fd, bytes.constData(), size_t(bytes.size())) == bytes.size();
    return ::close(fd) == 0 && wrote;
}

QByteArray bytesAt(const QByteArray &path)
{
    QByteArray out;
    const int fd = ::open(path.constData(), O_RDONLY);
    if (fd < 0)
        return QByteArrayLiteral("<none>");
    char buffer[256];
    ssize_t got = 0;
    while ((got = ::read(fd, buffer, sizeof buffer)) > 0)
        out.append(buffer, got);
    ::close(fd);
    return out;
}

bool there(const QByteArray &path)
{
    struct stat info { };
    return ::lstat(path.constData(), &info) == 0;
}

}

class LibraryPutBackReasonTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup() { qunsetenv("LINUXBEE_LEFTOVER_AGE"); }
    void aFolderThatCannotBeWrittenIsSaid();
    void aNameNotUtf8IsPutBackByItsBytes();
    void aNameNotUtf8ThatIsTakenIsKept();

private:
    QTemporaryDir m_dir;
    int m_round = 0;
    QString m_music;
    QByteArray m_bytes; // the music folder's path, as bytes
    std::unique_ptr<Library> m_library;
};

void LibraryPutBackReasonTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    QVERIFY(m_dir.isValid());
    const QString round = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round); // a folder of each row's own
    m_music = round + QStringLiteral("/music");
    m_bytes = QFile::encodeName(m_music);
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/.linuxbee-replaced-1")));
    m_library = Library::open(round + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void LibraryPutBackReasonTest::aFolderThatCannotBeWrittenIsSaid()
{
    const QByteArray waiting = m_bytes + "/.linuxbee-replaced-1/a.mp3";
    QVERIFY(makeFile(waiting, "the old a"));
    QVERIFY(::chmod(m_bytes.constData(), 0555) == 0);
    if (::access(m_bytes.constData(), W_OK) == 0) {
        ::chmod(m_bytes.constData(), 0755);
        QSKIP("this user can write a folder of mode 0555 (root?)");
    }
    const ScanReport r = m_library->scan({ m_music }, options());
    ::chmod(m_bytes.constData(), 0755);
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideKept, QStringList()); // no file has its name
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().waiting, QFile::decodeName(waiting));
    QCOMPARE(r.setAsideNotPutBack.first().why, QStringLiteral("the folder could not be written"));
    QCOMPARE(bytesAt(waiting), QByteArray("the old a"));
    QVERIFY(!there(m_bytes + "/a.mp3"));
}

void LibraryPutBackReasonTest::aNameNotUtf8IsPutBackByItsBytes()
{
    const QByteArray waiting = m_bytes + "/.linuxbee-replaced-1/caf\xe9.mp3";
    const QByteArray real = m_bytes + "/caf\xe9.mp3";
    QVERIFY(makeFile(waiting, "the old caf\xe9"));
    const ScanReport r = m_library->scan({ m_music }, options());
    QCOMPARE(bytesAt(real), QByteArray("the old caf\xe9"));
    QVERIFY(!there(waiting));
    QVERIFY(!there(m_bytes + "/.linuxbee-replaced-1")); // left empty, so taken away
    QCOMPARE(r.setAsidePutBack, QStringList({ shownPath(real) }));
    QCOMPARE(r.setAsideKept, QStringList());
    QVERIFY(r.setAsideNotPutBack.isEmpty());
    QVERIFY(r.setAsideUnchecked.isEmpty());
}

void LibraryPutBackReasonTest::aNameNotUtf8ThatIsTakenIsKept()
{
    const QByteArray waiting = m_bytes + "/.linuxbee-replaced-1/caf\xe9.mp3";
    const QByteArray real = m_bytes + "/caf\xe9.mp3";
    QVERIFY(makeFile(waiting, "the old caf\xe9"));
    QVERIFY(makeFile(real, "the new caf\xe9"));
    const ScanReport r = m_library->scan({ m_music }, options());
    QCOMPARE(bytesAt(real), QByteArray("the new caf\xe9"));
    QCOMPARE(bytesAt(waiting), QByteArray("the old caf\xe9"));
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideKept, QStringList({ shownPath(waiting) }));
    QVERIFY(r.setAsideNotPutBack.isEmpty());
}

QTEST_GUILESS_MAIN(LibraryPutBackReasonTest)
#include "tst_library_putback_reason.moc"
