// LOCKED ACCEPTANCE TEST (a name whose UTF-8 is cut off at its end is not valid UTF-8; fix-u1).
// Written by the reviewer, not the builder. The builder makes these pass by changing src/, never
// by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/library.md (L-NAMES) and delete-files.md (NM-UTF8). The review of
// C1, note 1: `trunc\xE2\x82` (the first two bytes of a three-byte letter, then the end) passed
// both checks, since a decoder that keeps its state holds an unfinished letter back instead of
// calling it an error. Every name is made here, by its bytes.
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "files/musicfiles.h"
#include "files/names.h"

using namespace linuxbee;

namespace {

bool makeFile(const QByteArray &path)
{
    const int fd = ::open(path.constData(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0)
        return false;
    const bool wrote = ::write(fd, "x", 1) == 1;
    return ::close(fd) == 0 && wrote;
}

}

class NamesCutUtf8Test : public QObject {
    Q_OBJECT
private slots:
    void aCutOffFileNameIsCounted();
    void aCutOffFolderIsCountedAndNotGoneInto();
    void aWholeLetterAtTheEndIsNotCounted();
    void aCutOffNameIsFoundWhereItIsNot();
};

void NamesCutUtf8Test::aCutOffFileNameIsCounted()
{
    QTemporaryDir dir;
    const QString root = QDir(dir.path()).canonicalPath();
    QVERIFY(makeFile(QFile::encodeName(root) + "/trunc\xE2\x82"));
    const UnreadableNames found = unreadableNamesBelow({ root });
    QCOMPARE(found.names, 1);
    QCOMPARE(found.folders, QStringList({ root }));
}

void NamesCutUtf8Test::aCutOffFolderIsCountedAndNotGoneInto()
{
    QTemporaryDir dir;
    const QString root = QDir(dir.path()).canonicalPath();
    const QByteArray folder = QFile::encodeName(root) + "/cut\xE2\x82";
    QVERIFY(::mkdir(folder.constData(), 0755) == 0);
    QVERIFY(makeFile(folder + "/caf\xe9.mp3")); // inside: not gone into, so not counted
    const UnreadableNames found = unreadableNamesBelow({ root });
    QCOMPARE(found.names, 1);
    QCOMPARE(found.folders, QStringList({ root }));
}

void NamesCutUtf8Test::aWholeLetterAtTheEndIsNotCounted()
{
    QTemporaryDir dir;
    const QString root = QDir(dir.path()).canonicalPath();
    QVERIFY(
        makeFile(QFile::encodeName(root) + "/price\xE2\x82\xAC")); // ends with a whole euro sign
    const UnreadableNames found = unreadableNamesBelow({ root });
    QCOMPARE(found.names, 0);
    QCOMPARE(found.folders, QStringList());
}

void NamesCutUtf8Test::aCutOffNameIsFoundWhereItIsNot()
{
    // NM-UTF8: the path a program holds is the stand-in reading of the name; the entry is found
    // by its bytes in the folder above.
    QTemporaryDir dir;
    const QString root = QDir(dir.path()).canonicalPath();
    QVERIFY(makeFile(QFile::encodeName(root) + "/trunc\xE2\x82"));
    const QString read = root + QLatin1Char('/') + QString::fromUtf8("trunc\xE2\x82");
    QCOMPARE(notUtf8Where(read), NotUtf8::TheFile);
    const QByteArray folder = QFile::encodeName(root) + "/cut\xE2\x82";
    QVERIFY(::mkdir(folder.constData(), 0755) == 0);
    QCOMPARE(notUtf8Where(root + QLatin1Char('/') + QString::fromUtf8("cut\xE2\x82")
                 + QStringLiteral("/song.mp3")),
        NotUtf8::AFolder);
}

QTEST_GUILESS_MAIN(NamesCutUtf8Test)
#include "tst_names_cut_utf8.moc"
