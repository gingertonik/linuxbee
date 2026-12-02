// LOCKED ACCEPTANCE TEST (2g, the names part: a path is said by one rule, the sweeps hold names by
// their bytes, a half-made file with a second name is not removed, and the put-back's second-name
// path counts only its own file). Written by the planner, not the builder. The builder makes these
// pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/delete-files.md (NM-SHOWN), library.md (L-SETASIDE, L-LEFTOVERS,
// L-OPEN-LEFTOVERS), playlists.md (Y-LEFTOVERS). The reviews of fix-u2a (items 1, 3, 4, 5, 6),
// fix-u2b (items 2, 3) and fix-u2c (3, 4): two names that are not UTF-8 and read alike were said as
// the same line (U+FFFD); a spare in a playlist folder whose name is not UTF-8 was passed over without
// a word; a hard link named like a half-made file lost that name; the put-back counted a file at
// the second name as its own without looking; a refused take-back of the second name was said as a
// plain refusal. LINUXBEE_LEFTOVER_AGE is 0. Every file is made here, by its bytes.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include <cerrno>
#include <memory>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/names.h"
#include "files/trashtidy.h"
#include "library/library.h"
#include "library/setaside.h"
#include "playlists/playliststore.h"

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

bool there(const QByteArray &path)
{
    struct stat info { };
    return ::lstat(path.constData(), &info) == 0;
}

// What a path is said as, written out here by NM-SHOWN for the rows (not by the code under test).
QString said(const QByteArray &asciiPrefix, const char *rest)
{
    return QString::fromUtf8(asciiPrefix) + QString::fromLatin1(rest);
}

// The put-back's calls, answered where a row says; the defaults come back after.
struct Seam {
    setaside::MoveIo saved = setaside::moveIo();
    ~Seam() { setaside::moveIo() = saved; }
};

}

class SweepsNamesTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    // NM-SHOWN
    void aPathIsSaidByOneRule_data();
    void aPathIsSaidByOneRule();

    // L-SETASIDE and L-LEFTOVERS
    void aLeftoverNotUtf8IsRemovedAndSaidByItsBytes();
    void twoKeptNamesThatReadAlikeAreTwoLinesInOrder();
    void aPutBackNameIsSaidByItsBytesAndInTheOrderSaid();
    void aLeftoverWithASecondNameIsLeftAndSaid();
    void aRefusedTakeBackSaysTheFileHasTwoNames();
    void aSecondNameThatIsAnotherFileIsNotCountedAsPutBack();

    // Y-LEFTOVERS
    void aSpareInAFolderNotUtf8IsRemovedAndSaid();
    void aSpareWithASecondNameIsLeftAndSaid();

    // L-OPEN-LEFTOVERS
    void aLibraryCopyWithASecondNameIsLeftAndSaid();

    // FD-TIDY
    void aTrashFileNotUtf8IsSaidByItsBytes();

private:
    ScanReport scan() { return m_library->scan({ m_music }, options()); }
    QByteArray waiting(const QByteArray &name) const
    {
        return m_bytes + "/.linuxbee-replaced-1/" + name;
    }
    QByteArray real(const QByteArray &name) const { return m_bytes + '/' + name; }

    QTemporaryDir m_dir;
    int m_round = 0;
    QString m_roundPath;
    QString m_music;
    QByteArray m_bytes; // the music folder's path, as bytes (valid UTF-8: the temporary folder)
    std::unique_ptr<Library> m_library;
};

void SweepsNamesTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    QVERIFY(m_dir.isValid());
    m_roundPath = QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/r")
        + QString::number(++m_round);
    m_music = m_roundPath + QStringLiteral("/music");
    m_bytes = QFile::encodeName(m_music);
    QVERIFY(QDir().mkpath(m_music + QStringLiteral("/.linuxbee-replaced-1")));
    m_library = Library::open(m_roundPath + QStringLiteral("/library.db"));
    QVERIFY(m_library);
}

void SweepsNamesTest::cleanup()
{
    m_library.reset();
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

// ---- NM-SHOWN ------------------------------------------------------------------------------

void SweepsNamesTest::aPathIsSaidByOneRule_data()
{
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("shown");
    QTest::newRow("plain") << QByteArray("/m/a.mp3") << QStringLiteral("/m/a.mp3");
    QTest::newRow("valid UTF-8 kept") << QByteArray("/m/caf\xc3\xa9.mp3")
                                      << QString::fromUtf8("/m/caf\xc3\xa9.mp3");
    QTest::newRow("four-byte letter kept")
        << QByteArray("/m/\xf0\x9f\x8e\xb5.mp3") << QString::fromUtf8("/m/\xf0\x9f\x8e\xb5.mp3");
    QTest::newRow("a Latin-1 byte") << QByteArray("/m/caf\xe9.mp3")
                                    << QStringLiteral("/m/caf\\xE9.mp3");
    QTest::newRow("two bytes, two escapes") << QByteArray("/\xe9t\xe9/x")
                                            << QStringLiteral("/\\xE9t\\xE9/x");
    QTest::newRow("a letter cut off at the end")
        << QByteArray("/m/trunc\xe2\x82") << QStringLiteral("/m/trunc\\xE2\\x82");
    QTest::newRow("an overlong form") << QByteArray("/m/\xc0\xaf") << QStringLiteral("/m/\\xC0\\xAF");
    QTest::newRow("an overlong three-byte form")
        << QByteArray("/m/\xe0\x80\xaf") << QStringLiteral("/m/\\xE0\\x80\\xAF");
    QTest::newRow("an overlong four-byte form")
        << QByteArray("/m/\xf0\x80\x80\xaf") << QStringLiteral("/m/\\xF0\\x80\\x80\\xAF");
    QTest::newRow("a surrogate") << QByteArray("/m/\xed\xa0\x80") << QStringLiteral("/m/\\xED\\xA0\\x80");
    QTest::newRow("above U+10FFFF")
        << QByteArray("/m/\xf4\x90\x80\x80") << QStringLiteral("/m/\\xF4\\x90\\x80\\x80");
    QTest::newRow("a lone continuation byte") << QByteArray("/m/a\x80z")
                                              << QStringLiteral("/m/a\\x80z");
    QTest::newRow("a bad lead, then a good letter")
        << QByteArray("/m/\xe2\xc3\xa9") << (QStringLiteral("/m/\\xE2") + QChar(0xE9));
    QTest::newRow("an escape's text in a valid name is as it is")
        << QByteArray("/m/a\\xE9.mp3") << QStringLiteral("/m/a\\xE9.mp3");
}

void SweepsNamesTest::aPathIsSaidByOneRule()
{
    QFETCH(QByteArray, bytes);
    QFETCH(QString, shown);
    QCOMPARE(shownPath(bytes), shown);
}

// ---- L-SETASIDE, L-LEFTOVERS ---------------------------------------------------------------

void SweepsNamesTest::aLeftoverNotUtf8IsRemovedAndSaidByItsBytes()
{
    // U2a item 6: the half-made file is held and removed by its bytes, and said as NM-SHOWN.
    const QByteArray leftover = real(".lbpart-abc123-caf\xe9.mp3");
    QVERIFY(makeFile(leftover, "half"));
    const ScanReport r = scan();
    QCOMPARE(r.leftoversRemoved, QStringList({ said(m_bytes, "/.lbpart-abc123-caf\\xE9.mp3") }));
    QVERIFY(!there(leftover));
}

void SweepsNamesTest::twoKeptNamesThatReadAlikeAreTwoLinesInOrder()
{
    // U2a item 1: `caf\xe9` and `caf\xe8` were two lines that read the same.
    QVERIFY(makeFile(waiting("caf\xe9.mp3"), "old e9"));
    QVERIFY(makeFile(waiting("caf\xe8.mp3"), "old e8"));
    QVERIFY(makeFile(real("caf\xe9.mp3"), "new e9"));
    QVERIFY(makeFile(real("caf\xe8.mp3"), "new e8"));
    const ScanReport r = scan();
    QCOMPARE(r.setAsideKept,
        QStringList({ said(m_bytes, "/.linuxbee-replaced-1/caf\\xE8.mp3"),
            said(m_bytes, "/.linuxbee-replaced-1/caf\\xE9.mp3") }));
}

void SweepsNamesTest::aPutBackNameIsSaidByItsBytesAndInTheOrderSaid()
{
    // U2a item 4: ascending is the order of the texts said. `\xE9.mp3` is said with a backslash,
    // which comes before `b`; its byte, 0xE9, would come after.
    QVERIFY(makeFile(waiting("b.mp3"), "b"));
    QVERIFY(makeFile(waiting("\xe9.mp3"), "e9"));
    const ScanReport r = scan();
    QCOMPARE(r.setAsidePutBack,
        QStringList({ said(m_bytes, "/\\xE9.mp3"), said(m_bytes, "/b.mp3") }));
    QVERIFY(there(real("\xe9.mp3")));
}

void SweepsNamesTest::aLeftoverWithASecondNameIsLeftAndSaid()
{
    // U2b item 3: a file named like a half-made file that has another name too is not removed
    // (that name would be lost), and is said as not checked.
    const QByteArray leftover = real(".lbsave-abc123-x.mp3");
    QVERIFY(makeFile(real("keep.mp3"), "the user's"));
    QVERIFY(::link(real("keep.mp3").constData(), leftover.constData()) == 0);
    const ScanReport r = scan();
    QCOMPARE(r.leftoversRemoved, QStringList());
    QCOMPARE(r.leftoversUnchecked, QStringList({ QString::fromUtf8(leftover) }));
    QVERIFY(there(leftover));
    QVERIFY(there(real("keep.mp3")));
}

void SweepsNamesTest::aRefusedTakeBackSaysTheFileHasTwoNames()
{
    // U2a item 5: no never-replacing rename (EINVAL); the second name is made; the first cannot be
    // taken away (EPERM), and neither can the second. The file is at both names, and is said so.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    const QByteArray from = waiting("a.mp3");
    const QByteArray to = real("a.mp3");
    ScanReport r;
    {
        const Seam seam;
        setaside::moveIo().renameNoReplace = [](const char *, const char *) {
            errno = EINVAL;
            return -1;
        };
        setaside::moveIo().unlink = [](const char *) {
            errno = EPERM;
            return -1;
        };
        r = scan();
    }
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 1);
    QCOMPARE(r.setAsideNotPutBack.first().waiting, QString::fromUtf8(from));
    QCOMPARE(r.setAsideNotPutBack.first().why,
        QStringLiteral("the folder could not be written; it is at its own name as well"));
    QVERIFY(there(from));
    QVERIFY(there(to));
}

void SweepsNamesTest::aSecondNameThatIsAnotherFileIsNotCountedAsPutBack()
{
    // U2a item 3: on the second-name path, the file at the real name after the first is gone is
    // put back only when it is the file held. Here another program's file is there instead.
    QVERIFY(makeFile(waiting("a.mp3"), "the old a"));
    const QByteArray to = real("a.mp3");
    ScanReport r;
    {
        const Seam seam;
        setaside::moveIo().renameNoReplace = [](const char *, const char *) {
            errno = EINVAL;
            return -1;
        };
        setaside::moveIo().link = [](const char *, const char *target) {
            return makeFile(QByteArray(target), "another program's") ? 0 : -1;
        };
        r = scan();
    }
    QCOMPARE(r.setAsidePutBack, QStringList());
    QCOMPARE(r.setAsideNotPutBack.size(), 0);
    QVERIFY(there(to));
}

// ---- Y-LEFTOVERS ---------------------------------------------------------------------------

void SweepsNamesTest::aSpareInAFolderNotUtf8IsRemovedAndSaid()
{
    // U2b item 2: a spare in a playlist folder whose name is not UTF-8 was passed over silently.
    const QString folder = m_roundPath + QStringLiteral("/playlists");
    QVERIFY(QDir().mkpath(folder));
    const QByteArray bytes = QFile::encodeName(folder);
    QVERIFY(::mkdir((bytes + "/\xe9t\xe9").constData(), 0755) == 0);
    const QByteArray spare = bytes + "/\xe9t\xe9/.lbsave-abc123";
    QVERIFY(makeFile(spare, "half"));
    PlaylistStore store(folder);
    QStringList unchecked;
    QList<NotRemovedFile> notRemoved;
    const QStringList removed = store.removeLeftovers(&unchecked, &notRemoved);
    QCOMPARE(removed, QStringList({ said(bytes, "/\\xE9t\\xE9/.lbsave-abc123") }));
    QCOMPARE(unchecked, QStringList());
    QVERIFY(!there(spare));
}

void SweepsNamesTest::aSpareWithASecondNameIsLeftAndSaid()
{
    const QString folder = m_roundPath + QStringLiteral("/playlists");
    QVERIFY(QDir().mkpath(folder));
    const QByteArray bytes = QFile::encodeName(folder);
    QVERIFY(makeFile(bytes + "/mine.m3u8", "#EXTM3U\n"));
    const QByteArray spare = bytes + "/.lbsave-abc123";
    QVERIFY(::link((bytes + "/mine.m3u8").constData(), spare.constData()) == 0);
    PlaylistStore store(folder);
    QStringList unchecked;
    const QStringList removed = store.removeLeftovers(&unchecked, nullptr);
    QCOMPARE(removed, QStringList());
    QCOMPARE(unchecked, QStringList({ QString::fromUtf8(spare) }));
    QVERIFY(there(spare));
}

// ---- L-OPEN-LEFTOVERS ----------------------------------------------------------------------

void SweepsNamesTest::aLibraryCopyWithASecondNameIsLeftAndSaid()
{
    m_library.reset();
    const QByteArray folder = QFile::encodeName(m_roundPath);
    const QByteArray copy = folder + "/.lbcopy-ABC123";
    QVERIFY(makeFile(folder + "/kept-by-hand.db", "a copy the user keeps"));
    QVERIFY(::link((folder + "/kept-by-hand.db").constData(), copy.constData()) == 0);
    m_library = Library::open(m_roundPath + QStringLiteral("/library.db"));
    QVERIFY(m_library);
    QCOMPARE(m_library->leftoversAtOpening(), QStringList());
    QCOMPARE(m_library->leftoversUncheckedAtOpening(), QStringList({ QString::fromUtf8(copy) }));
    QVERIFY(there(copy));
}

// ---- FD-TIDY -------------------------------------------------------------------------------

void SweepsNamesTest::aTrashFileNotUtf8IsSaidByItsBytes()
{
    const QString home = m_roundPath + QStringLiteral("/Trash");
    QVERIFY(QDir().mkpath(home + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(home + QStringLiteral("/info")));
    const QByteArray bytes = QFile::encodeName(home);
    QVERIFY(makeFile(bytes + "/files/caf\xe9.mp3", "no record"));
    const TrashTidy t = tidyTrashesAt(home, QString());
    QCOMPARE(t.noRecord, QStringList({ said(bytes, "/files/caf\\xE9.mp3") }));
}

QTEST_MAIN(SweepsNamesTest)
#include "tst_sweeps_names.moc"
