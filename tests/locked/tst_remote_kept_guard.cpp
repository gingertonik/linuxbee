// LOCKED ACCEPTANCE TEST (N-9b2: no part of linuxBee takes a kept copy for a file of the library). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-KEPT, RM-GUARD).
// Everything is made under a folder of the test's: <dir>/data/remote/kept/<64 hex digits>/ holds a kept.db and files/, with
// copies in it (RM-PIN, where).
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <cstdio>
#include <memory>

#include "convert/converter.h"
#include "files/musicfiles.h"
#include "files/trash.h"
#include "library/foldermonitor.h"
#include "library/library.h"
#include "library/setaside.h"
#include "organise/organiser.h"
#include "playlists/playliststore.h"
#include "remote/guard.h"
#include "remote/remote.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

const QString kHash = QStringLiteral("fce2f0165e261e3bfefe91a056a50369ace3de18abbe7e341f1fb08dcf856ba4");
const QString kWords = QStringLiteral("Tracks on Navidrome cannot be changed here: their files are on the server.");

QByteArray sha(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256) : QByteArray();
}

bool put(const QString &to)
{
    return QDir().mkpath(QFileInfo(to).absolutePath()) && QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), to)
        && QFile::setPermissions(to, QFile::ReadOwner | QFile::WriteOwner);
}

}

class RemoteKeptGuardTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void aKeptCopyIsToldByItsPlace();
    void itIsOneWithItsListGoneToo();
    void aLinkAboveItIsNoWayIn();
    void theSearchForMusicPassesItBy();
    void theSweepOfAScanPassesItBy_data();
    void theSweepOfAScanPassesItBy();
    void itsFolderIsNotWatched();
    void aScanAddsNoneOfThem();
    void noTagIsWritten();
    void nothingIsOrganised();
    void theTrashAndConvertRefuse();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_top, m_place, m_files, m_copy, m_mine;
    QByteArray m_sum;
};

void RemoteKeptGuardTest::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    m_top = QDir(m_dir->path()).canonicalPath();
    m_place = m_top + QStringLiteral("/data/remote/kept/") + kHash;
    m_files = m_place + QStringLiteral("/files");
    m_copy = m_files + QStringLiteral("/0123456789abcdef.flac");
    m_mine = m_top + QStringLiteral("/data/music/mine.flac"); // the owner's own, beside it
    QVERIFY(put(m_copy));
    QVERIFY(put(m_mine));
    QFile db(m_place + QStringLiteral("/kept.db"));
    QVERIFY(db.open(QIODevice::WriteOnly));
    m_sum = sha(m_copy);
    QVERIFY(!m_sum.isEmpty());
}

void RemoteKeptGuardTest::aKeptCopyIsToldByItsPlace()
{
    // RM-KEPT: whatever is in `kept/<64 hex digits>/files`, and that folder. No setting says where it is: every profile's
    // are known, and the command line's.
    for (const QString &path : { m_copy, m_files, m_files + QStringLiteral("/"), m_files + QStringLiteral("/not/yet/there.flac"),
             m_files + QStringLiteral("/../files/x.flac"), m_top + QStringLiteral("/data/music/../remote/kept/") + kHash + QStringLiteral("/files/x.flac"),
             QStringLiteral("/not/here/kept/") + kHash + QStringLiteral("/files/x.flac"),
             m_files + QStringLiteral("//x.flac") }) {
        QVERIFY2(remote::isKeptCopy(path), qPrintable(path));
        QVERIFY2(remote::claimsRemote(path), qPrintable(path));
        QVERIFY2(!remote::isRemote(path), qPrintable(path)); // it is no track of a server's
    }
    // not: the list, what is beside, a folder `files` elsewhere, a place whose name is not such a hash, names that only
    // begin or end so, a text
    const QString kept = m_top + QStringLiteral("/data/remote/kept/");
    const QStringList others { m_top + QStringLiteral("/data/music/files/x.flac"), m_place + QStringLiteral("/files2/x.flac"),
        m_place + QStringLiteral("/files%2Fx.flac"),
        m_place + QStringLiteral("/myfiles/x.flac"), kept + kHash.left(63) + QStringLiteral("/files/x.flac"),
        kept + kHash + QStringLiteral("0/files/x.flac"), kept + kHash.toUpper() + QStringLiteral("/files/x.flac"),
        m_top + QStringLiteral("/data/remote/") + kHash + QStringLiteral("/files/x.flac"),
        m_top + QStringLiteral("/data/notkept/") + kHash + QStringLiteral("/files/x.flac") };
    for (const QString &path : others)
        QVERIFY(put(path));
    for (const QString &path : others + QStringList { m_mine, m_place + QStringLiteral("/kept.db"), m_place,
             m_files + QStringLiteral("/../x.flac"), QStringLiteral("files/x.flac"), QStringLiteral("/files/x.flac"),
             QStringLiteral("files"), QString() }) {
        QVERIFY2(!remote::isKeptCopy(path), qPrintable(path));
        QVERIFY2(!remote::claimsRemote(path), qPrintable(path));
    }
}

void RemoteKeptGuardTest::itIsOneWithItsListGoneToo()
{
    // RM-KEPT, RM-PIN: kept.db is gone or damaged while files/ is full. The copies are still no files of the library, and
    // nothing changes one.
    QVERIFY(QFile::remove(m_place + QStringLiteral("/kept.db")));
    QVERIFY(remote::isKeptCopy(m_copy));
    QVERIFY(remote::claimsRemote(m_copy));
    QCOMPARE(findMusicFiles(m_top), QStringList { m_mine });
    for (const QString &folder : directoriesToWatch({ m_top }, 1000))
        QVERIFY2(!folder.startsWith(m_files), qPrintable(folder));
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    QCOMPARE(int(writeTags(m_copy, change).status), int(WriteResult::Status::NotWritable));
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptGuardTest::aLinkAboveItIsNoWayIn()
{
    // RM-KEPT: a link in a library folder to the folder that holds `files`, and to the one above that.
    const QString links = m_top + QStringLiteral("/links");
    QVERIFY(QDir().mkpath(links));
    QVERIFY(QFile::link(m_place, links + QStringLiteral("/one")));
    QVERIFY(QFile::link(m_top + QStringLiteral("/data/remote/kept"), links + QStringLiteral("/all")));
    for (const QString &path : { links + QStringLiteral("/one/files/x.flac"), links + QStringLiteral("/one/files"),
             links + QStringLiteral("/all/") + kHash + QStringLiteral("/files/x.flac") })
        QVERIFY2(remote::leadsToKeptCopy(path) && !remote::claimsRemote(path), qPrintable(path));
    for (const QString &folder : { links, links + QStringLiteral("/one"), links + QStringLiteral("/all") }) {
        QCOMPARE(findMusicFiles(folder), QStringList());
        for (const QString &watched : directoriesToWatch({ folder }, 1000))
            QVERIFY2(!watched.contains(QStringLiteral("/files")), qPrintable(watched));
    }
}

void RemoteKeptGuardTest::theSearchForMusicPassesItBy()
{
    // RM-KEPT: a parent folder is searched and the copies are not in it; the folder itself, also by a link, holds none.
    QCOMPARE(findMusicFiles(m_top), QStringList { m_mine });
    QCOMPARE(findMusicFiles(m_top + QStringLiteral("/data/remote")), QStringList());
    QCOMPARE(findMusicFiles(m_files), QStringList());
    const QString link = m_top + QStringLiteral("/link");
    QVERIFY(QFile::link(m_files, link));
    QCOMPARE(findMusicFiles(link), QStringList());
    QFile odd(m_files + QStringLiteral("/x"));
    QVERIFY(odd.open(QIODevice::WriteOnly));
    odd.close();
    QCOMPARE(::rename(QFile::encodeName(m_files + QStringLiteral("/x")).constData(), (QFile::encodeName(m_files) + "/\xff\xfe.flac").constData()), 0);
    const QString above = m_top + QStringLiteral("/above");
    QVERIFY(QFile::link(m_place, above));
    const int complained = unreadableNamesBelow({ m_top, link, above }).names; // nor are its names complained about
    QCOMPARE(::remove((QFile::encodeName(m_files) + "/\xff\xfe.flac").constData()), 0); // QTemporaryDir cannot remove such a name
    QCOMPARE(complained, 0);
}

void RemoteKeptGuardTest::theSweepOfAScanPassesItBy_data()
{
    QTest::addColumn<QString>("from"); // below the test's folder
    QTest::addColumn<bool>("mine"); // the owner's own leftovers are below it too
    QTest::newRow("a parent") << QString() << true;
    QTest::newRow("the folder of the server's address") << QStringLiteral("/data/remote/kept/") + kHash << false;
    QTest::newRow("the folder of the copies") << QStringLiteral("/data/remote/kept/") + kHash + QStringLiteral("/files") << false;
    QTest::newRow("a link to it") << QStringLiteral("/link") << false;
    QTest::newRow("a link to the folder it is in") << QStringLiteral("/above") << false;
}
void RemoteKeptGuardTest::theSweepOfAScanPassesItBy()
{
    // RM-KEPT, L-SETASIDE: a scan removes half-made files and gives files set aside their names back, below the library's folders. In a
    // folder of kept copies it does neither, whatever has such a name there. The owner's own are swept as ever.
    QFETCH(QString, from);
    QFETCH(bool, mine);
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    const auto unset = qScopeGuard([] { qunsetenv("LINUXBEE_LEFTOVER_AGE"); });
    QVERIFY(QFile::link(m_files, m_top + QStringLiteral("/link")));
    QVERIFY(QFile::link(m_place, m_top + QStringLiteral("/above")));
    const QStringList left { QStringLiteral("/.lbpart-aaaaaa-x.flac"), QStringLiteral("/.linuxbee-replaced-1/y.flac") };
    const QString own = m_top + QStringLiteral("/data/music");
    for (const QString &name : left) {
        QVERIFY(put(m_files + name));
        QVERIFY(put(own + name));
    }
    QTest::qWait(20); // older than the age of 0
    const setaside::Swept swept = setaside::sweepSetAside({ m_top + from });
    for (const QString &name : left)
        QVERIFY2(QFile::exists(m_files + name), qPrintable(name));
    QVERIFY(!QFile::exists(m_files + QStringLiteral("/y.flac")));
    for (const QString &path : swept.removed + swept.putBack + swept.kept + swept.unchecked + swept.leftoversUnchecked)
        QVERIFY2(path.startsWith(own), qPrintable(path));
    QCOMPARE(swept.removed.size(), mine ? 1 : 0);
    QCOMPARE(swept.putBack.size(), mine ? 1 : 0);
    QCOMPARE(QFile::exists(own + left.first()), !mine);
    QCOMPARE(QFile::exists(own + QStringLiteral("/y.flac")), mine);
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptGuardTest::itsFolderIsNotWatched()
{
    // RM-KEPT: a fetch must not wake the folder monitor. It writes in files/, and kept.db beside it.
    const QString same = m_top + QStringLiteral("/data/music/") + kHash; // the owner's own, not in a folder `kept`
    QVERIFY(put(same + QStringLiteral("/x.flac")));
    const QString his = m_top + QStringLiteral("/data/his"); // his own, with a link in it
    QVERIFY(QDir().mkpath(his));
    QVERIFY(QFile::link(m_files, his + QStringLiteral("/files")));
    QStringList watched = directoriesToWatch({ m_top }, 1000);
    QVERIFY(!watched.contains(m_place));
    QVERIFY(watched.contains(same) && watched.contains(his));
    QCOMPARE(directoriesToWatch({ his }, 1000), QStringList { his });
    QCOMPARE(directoriesToWatch({ m_place }, 1000), QStringList());
    const QString above = m_top + QStringLiteral("/above");
    QVERIFY(QFile::link(m_place, above));
    QCOMPARE(directoriesToWatch({ above }, 1000), QStringList());
    QVERIFY(watched.contains(m_top + QStringLiteral("/data/music")));
    for (const QString &folder : std::as_const(watched))
        QVERIFY2(!folder.startsWith(m_files), qPrintable(folder));
    QCOMPARE(directoriesToWatch({ m_files }, 1000), QStringList());
    const QString link = m_top + QStringLiteral("/link");
    QVERIFY(QFile::link(m_files, link));
    QCOMPARE(directoriesToWatch({ link }, 1000), QStringList());
}

void RemoteKeptGuardTest::aScanAddsNoneOfThem()
{
    // RM-KEPT: the library scanned over the parent, over the folder itself, and asked for the file by name.
    QString error;
    const std::unique_ptr<Library> library = Library::open(m_top + QStringLiteral("/library.db"), &error);
    QVERIFY2(library, qPrintable(error));
    ScanOptions options;
    options.now = QDateTime::fromSecsSinceEpoch(1797700000);
    const ScanReport report = library->scan({ m_top, m_files }, options);
    QCOMPARE(report.refused, QString());
    QCOMPARE(report.added.size(), 1); // the owner's own
    QCOMPARE(library->scan({ m_top }, options).added.size(), 0);
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptGuardTest::noTagIsWritten()
{
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    const WriteResult result = writeTags(m_copy, change);
    QCOMPARE(int(result.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(result.problems, QStringList { kWords });
    TagUndo undo(m_top + QStringLiteral("/undo"));
    int calls = 0;
    undo.begin(QStringLiteral("Edit"));
    undo.write(m_copy, change, [&calls](const QString &, const TagChanges &) {
        ++calls;
        return WriteResult();
    });
    undo.end();
    QCOMPARE(calls, 0);
    QCOMPARE(sha(m_copy), m_sum);
    QCOMPARE(int(writeTags(m_mine, change).status), int(WriteResult::Status::Ok)); // the owner's own file is as ever
}

void RemoteKeptGuardTest::nothingIsOrganised()
{
    // neither out of the folder nor into it
    OrganiseOptions options;
    options.targetRoot = m_top + QStringLiteral("/out");
    QList<PlannedMove> plan = planOrganise({ m_copy }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().remote);
    QVERIFY(plan.first().target.isEmpty());
    options.targetRoot = m_files;
    plan = planOrganise({ m_mine }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().target.isEmpty());
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptGuardTest::theTrashAndConvertRefuse()
{
    int calls = 0;
    const TrashMover mover = [&calls](const QString &, QString *) {
        ++calls;
        return true;
    };
    const QList<TrashOutcome> outcomes = moveFilesToTrashWith({ m_copy }, mover);
    QCOMPARE(outcomes.size(), 1);
    QCOMPARE(int(outcomes.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(outcomes.first().reason, kWords);
    QString where;
    QCOMPARE(int(sendToTrashWith(m_copy, &where, mover)), int(SendResult::NotTaken));
    QCOMPARE(calls, 0);
    for (const bool into : { false, true }) {
        ConvertJob job;
        job.source = into ? m_mine : m_copy;
        job.destination = into ? m_files + QStringLiteral("/out.mp3") : m_top + QStringLiteral("/out.mp3");
        job.ffmpegPath = QStringLiteral("/bin/false");
        const ConvertResult result = convertFile(job);
        QCOMPARE(int(result.status), int(ConvertResult::Status::InvalidJob));
        QCOMPARE(result.message, kWords);
    }
    PlaylistStore store(m_top + QStringLiteral("/playlists"));
    const QString id = store.create(QStringLiteral("Mix"), {}, nullptr);
    QCOMPARE(store.append(id, { m_mine, m_copy }), 1); // a copy's name is no lasting path
    QCOMPARE(sha(m_copy), m_sum);
}

QTEST_MAIN(RemoteKeptGuardTest)
#include "tst_remote_kept_guard.moc"
