// LOCKED ACCEPTANCE TEST (FD-INTRASH: a file already in a trash is never handed to the trash again).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// The finding: logs/security-audit-2026-12-16.md, F1 (reproduced on btrfs at 931e1b1). `linuxbeectl
// trash` on a file in the trash's own `files` folder said "trashed: X -> X"; the file came back under
// another name, its record named a file that no longer existed, restore broke, and the tidy removed the
// record after 600 s. Expected values: docs/spec/delete-files.md (FD-INTRASH). Every trash here is a
// folder of this test's own (XDG_DATA_HOME, set per test function); no real trash is touched.
// The trashes at the top of a disk (.Trash/UID, .Trash-UID) need a disk of their own: they are
// tools/trash-intrash-disk.sh's, which mounts one in a user name space.
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMap>
#include <QTemporaryDir>
#include <QtTest>

#include "files/trash.h"

using namespace linuxbee;

namespace {

const QString kWords = QStringLiteral("it is in the trash already");

// Every entry under a folder, by its path below it: the sha256 of a file, "dir" or "link".
QMap<QString, QByteArray> snapshot(const QString &root)
{
    QMap<QString, QByteArray> out;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        const QString key = QDir(root).relativeFilePath(path);
        if (info.isSymLink())
            out.insert(key, "link");
        else if (info.isDir())
            out.insert(key, "dir");
        else {
            QFile f(path);
            out.insert(key,
                f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex()
                                            : QByteArray("unreadable"));
        }
    }
    return out;
}

}

class TrashInTrashTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aFileInFilesIsRefusedAndTheMoverNeverAsked();
    void everySpellingIsRefused();
    void aFileInATrashedFolderIsRefused();
    void aRecordIsRefused();
    void theOneHelperRefusesToo();
    void theDesktopLibraryChangesNothingInTheTrash();
    void aFolderNamedLikeATrashElsewhereStillGoes();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_trash; // XDG_DATA_HOME/Trash
    QString m_inside; // a file that was trashed, with its record
    int m_asked = 0;
    TrashMover counting()
    {
        return [this](const QString &, QString *) {
            ++m_asked;
            return false;
        };
    }
    QString write(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
            QTest::qFail("could not write a file", __FILE__, __LINE__);
        return path;
    }
};

void TrashInTrashTest::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    qputenv("XDG_DATA_HOME", QFile::encodeName(m_dir->filePath(QStringLiteral("xdg-data"))));
    m_trash = m_dir->filePath(QStringLiteral("xdg-data/Trash"));
    m_inside = write(m_trash + QStringLiteral("/files/x.flac"), "the only copy");
    write(m_trash + QStringLiteral("/info/x.flac.trashinfo"),
        "[Trash Info]\nPath=" + QFile::encodeName(m_dir->filePath(QStringLiteral("music/x.flac")))
            + "\nDeletionDate=2026-12-16T12:00:00\n");
    m_asked = 0;
}

void TrashInTrashTest::aFileInFilesIsRefusedAndTheMoverNeverAsked()
{
    const auto before = snapshot(m_trash);
    const QList<TrashOutcome> out = moveFilesToTrashWith({ m_inside }, counting());
    QCOMPARE(out.size(), 1);
    QCOMPARE(int(out.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(out.first().reason, kWords);
    QCOMPARE(out.first().path, m_inside);
    QVERIFY(out.first().pathInTrash.isEmpty());
    QCOMPARE(m_asked, 0);
    QCOMPARE(snapshot(m_trash), before);
}

void TrashInTrashTest::everySpellingIsRefused()
{
    const auto before = snapshot(m_trash);
    // Through a linked folder, with dots, and through a link to the trash itself.
    QVERIFY(QFile::link(m_trash + QStringLiteral("/files"), m_dir->filePath(QStringLiteral("into-files"))));
    QVERIFY(QFile::link(m_trash, m_dir->filePath(QStringLiteral("into-trash"))));
    const QStringList spellings {
        m_trash + QStringLiteral("/files/../files/x.flac"),
        m_trash + QStringLiteral("/files/./x.flac"),
        m_dir->filePath(QStringLiteral("into-files/x.flac")),
        m_dir->filePath(QStringLiteral("into-trash/files/x.flac")),
    };
    for (const QString &one : spellings) {
        const QList<TrashOutcome> out = moveFilesToTrashWith({ one }, counting());
        QCOMPARE(out.size(), 1);
        QVERIFY2(out.first().status == TrashOutcome::Status::Refused && out.first().reason == kWords, qPrintable(one));
    }
    QCOMPARE(m_asked, 0);
    QCOMPARE(snapshot(m_trash), before);
}

void TrashInTrashTest::aFileInATrashedFolderIsRefused()
{
    // A folder trashed by a file manager: its files are in the trash too.
    const QString deep = write(m_trash + QStringLiteral("/files/Album/01.flac"), "deep");
    write(m_trash + QStringLiteral("/info/Album.trashinfo"), "[Trash Info]\nPath=/somewhere/Album\n");
    const auto before = snapshot(m_trash);
    const QList<TrashOutcome> out = moveFilesToTrashWith({ deep }, counting());
    QCOMPARE(int(out.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(out.first().reason, kWords);
    QCOMPARE(m_asked, 0);
    QCOMPARE(snapshot(m_trash), before);
}

void TrashInTrashTest::aRecordIsRefused()
{
    // A record is the trash's too: sending it would break the restore of the file it names.
    const auto before = snapshot(m_trash);
    const QList<TrashOutcome> out
        = moveFilesToTrashWith({ m_trash + QStringLiteral("/info/x.flac.trashinfo") }, counting());
    QCOMPARE(int(out.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(out.first().reason, kWords);
    QCOMPARE(m_asked, 0);
    QCOMPARE(snapshot(m_trash), before);
}

void TrashInTrashTest::theOneHelperRefusesToo()
{
    // FD-INTRASH sits in sendToTrashWith, the helper every caller shares (the organiser's replaced
    // file included), not only in the command's table.
    const auto before = snapshot(m_trash);
    QString where = QStringLiteral("untouched");
    QCOMPARE(int(sendToTrashWith(m_inside, &where, counting())), int(SendResult::NotTaken));
    QCOMPARE(where, QStringLiteral("untouched"));
    QCOMPARE(m_asked, 0);
    QVERIFY(!sendToTrash(m_inside, &where));
    QCOMPARE(snapshot(m_trash), before);
}

void TrashInTrashTest::theDesktopLibraryChangesNothingInTheTrash()
{
    // The real library, no stand-in: what the finding did. On 931e1b1 the trash changes here.
    const auto before = snapshot(m_trash);
    const QList<TrashOutcome> out = moveFilesToTrash({ m_inside });
    QCOMPARE(out.size(), 1);
    QCOMPARE(int(out.first().status), int(TrashOutcome::Status::Refused));
    const auto after = snapshot(m_trash);
    if (after != before) {
        // Say where the bytes went, for the review (the finding's least-trusted link).
        const QByteArray sum = before.value(QStringLiteral("files/x.flac"));
        QStringList holding;
        for (auto it = after.cbegin(); it != after.cend(); ++it)
            if (it.value() == sum)
                holding.append(it.key());
        qWarning("the trash changed; the bytes are now at: %s", qPrintable(holding.join(u", ")));
    }
    QCOMPARE(after, before);
}

void TrashInTrashTest::aFolderNamedLikeATrashElsewhereStillGoes()
{
    // Identity, not spelling: a folder called Trash/files that is not a trash a file here can go to.
    const QString look = write(m_dir->filePath(QStringLiteral("music/Trash/files/y.flac")), "y");
    const QList<TrashOutcome> out = moveFilesToTrash({ look });
    QCOMPARE(int(out.first().status), int(TrashOutcome::Status::Trashed));
    QVERIFY(!QFile::exists(look));
    QCOMPARE(out.first().pathInTrash, m_trash + QStringLiteral("/files/y.flac"));
    // The file that was in the trash before is as it was.
    QFile f(m_inside);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArray("the only copy"));
}

QTEST_MAIN(TrashInTrashTest)
#include "tst_trash_intrash.moc"
