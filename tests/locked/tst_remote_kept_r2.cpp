// LOCKED ACCEPTANCE TEST (N-9b2 round 2: who only asks goes by the text; who writes looks where the path leads). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-KEPT, RM-GUARD).
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <dlfcn.h>
#include <memory>

#include "convert/converter.h"
#include "files/trash.h"
#include "library/library.h"
#include "organise/organiser.h"
#include "playlists/playliststore.h"
#include "remote/guard.h"
#include "remote/remote.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

// Every realpath of this program goes through here and is counted: linuxBee's, and Qt's (canonicalFilePath), which calls the checked one.
static std::atomic<int> g_looks { 0 };
extern "C" __attribute__((visibility("default"))) char *countedRealpath(const char *name, char *resolved) noexcept __asm__("realpath");
extern "C" char *countedRealpath(const char *name, char *resolved) noexcept
{
    using Real = char *(*)(const char *, char *);
    static const Real real = reinterpret_cast<Real>(::dlsym(RTLD_NEXT, "realpath"));
    ++g_looks;
    return real(name, resolved);
}
extern "C" __attribute__((visibility("default"))) char *countedRealpathChk(const char *name, char *resolved, std::size_t size) noexcept __asm__("__realpath_chk");
extern "C" char *countedRealpathChk(const char *name, char *resolved, std::size_t size) noexcept
{
    using Real = char *(*)(const char *, char *, std::size_t);
    static const Real real = reinterpret_cast<Real>(::dlsym(RTLD_NEXT, "__realpath_chk"));
    ++g_looks;
    return real(name, resolved, size);
}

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

TagChanges titled()
{
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    return change;
}

}

class RemoteKeptRound2Test : public QObject {
    Q_OBJECT
private slots:
    void init();
    void askingLooksAtNothing();
    void aRescanLooksNoMoreBelowFiles();
    void aRelativePathIsTakenFromTheWorkingFolder();
    void theToolsFollowTheLinks_data();
    void theToolsFollowTheLinks();
    void aLinkToOneCopy();
    void hisOwnLinksStayInThePath();
    void noTemplateLeadsIntoThem_data();
    void noTemplateLeadsIntoThem();
    void noLibraryIsMadeAmongThem();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_top, m_place, m_files, m_copy, m_mine;
    QByteArray m_sum;
};

void RemoteKeptRound2Test::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    m_top = QDir(m_dir->path()).canonicalPath();
    m_place = m_top + QStringLiteral("/data/remote/kept/") + kHash;
    m_files = m_place + QStringLiteral("/files");
    m_copy = m_files + QStringLiteral("/0123456789abcdef.flac");
    m_mine = m_top + QStringLiteral("/data/music/mine.flac"); // the owner's own
    QVERIFY(put(m_copy));
    QVERIFY(put(m_mine));
    m_sum = sha(m_copy);
    QVERIFY(!m_sum.isEmpty());
}

void RemoteKeptRound2Test::askingLooksAtNothing()
{
    // RM-KEPT: the player, the bar, a playlist and the library ask of every path they are given, on the window's thread. On a drive that
    // answers late each look holds the window, so there is none, whatever the folders are called.
    const QString below = m_top + QStringLiteral("/data/files/a/files/");
    QVERIFY(put(below + QStringLiteral("x.flac")));
    PlaylistStore store(m_top + QStringLiteral("/playlists"));
    const QString id = store.create(QStringLiteral("Mix"), {}, nullptr);
    QStringList paths;
    for (int i = 0; i < 50; ++i)
        paths.append(below + QString::number(i) + QStringLiteral(".flac"));
    g_looks = 0;
    QVERIFY(QFileInfo(m_mine).canonicalFilePath() == m_mine);
    QVERIFY(g_looks > 0); // it does count
    g_looks = 0;
    for (const QString &path : std::as_const(paths)) {
        QVERIFY(!remote::isKeptCopy(path));
        QVERIFY(!remote::claimsRemote(path));
    }
    QVERIFY(remote::claimsRemote(m_copy));
    QCOMPARE(g_looks.load(), 0);
    QCOMPARE(store.append(id, paths), 50);
    QVERIFY2(g_looks < 10, qPrintable(QString::number(g_looks)));
}

void RemoteKeptRound2Test::aRescanLooksNoMoreBelowFiles()
{
    // A library folder with a part named `files` was rescanned 75% slower: its name was resolved once and more for every known track. The
    // looks are counted, not the time: as many as below a folder with another name, but for a few for the folders themselves.
    int looks[2] = { 0, 0 };
    const QString names[2] = { QStringLiteral("/data/one/files"), QStringLiteral("/data/two/sounds") };
    for (int at = 0; at < 2; ++at) {
        for (int i = 0; i < 100; ++i)
            QVERIFY(put(m_top + names[at] + QStringLiteral("/a/%1.flac").arg(i)));
        QString error;
        const std::unique_ptr<Library> library = Library::open(m_top + QStringLiteral("/library%1.db").arg(at), &error);
        QVERIFY2(library, qPrintable(error));
        ScanOptions options;
        options.now = QDateTime::fromSecsSinceEpoch(1797700000);
        QCOMPARE(library->scan({ m_top + names[at] }, options).added.size(), 100);
        g_looks = 0;
        QCOMPARE(library->scan({ m_top + names[at] }, options).added.size(), 0);
        looks[at] = g_looks;
    }
    QVERIFY2(looks[0] < looks[1] + 20 && looks[1] < 50, qPrintable(QStringLiteral("%1 and %2").arg(looks[0]).arg(looks[1])));
}

void RemoteKeptRound2Test::aRelativePathIsTakenFromTheWorkingFolder()
{
    const QString was = QDir::currentPath();
    const auto back = qScopeGuard([&was] { QDir::setCurrent(was); });
    QVERIFY(QDir::setCurrent(m_place));
    QVERIFY(remote::isKeptCopy(QStringLiteral("files/0123456789abcdef.flac")));
    QVERIFY(remote::claimsRemote(QStringLiteral("./files/0123456789abcdef.flac")));
    QVERIFY(!remote::claimsRemote(QStringLiteral("kept.db")));
    QCOMPARE(int(writeTags(QStringLiteral("files/0123456789abcdef.flac"), titled()).status), int(WriteResult::Status::NotWritable));
    QVERIFY(QDir::setCurrent(m_files));
    QVERIFY(remote::claimsRemote(QStringLiteral("0123456789abcdef.flac")));
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptRound2Test::theToolsFollowTheLinks_data()
{
    QTest::addColumn<QString>("folder"); // it leads to files/
    QTest::newRow("a link to it, another name") << QStringLiteral("/songs");
    QTest::newRow("a link to the folder above") << QStringLiteral("/one/files");
    QTest::newRow("two folders of that name") << QStringLiteral("/files/one/files");
    QTest::newRow("up from where a link leads") << QStringLiteral("/songs/../files");
}
void RemoteKeptRound2Test::theToolsFollowTheLinks()
{
    // RM-KEPT: a tool about to write, move, remove or trash resolves the path first. By the text none of these is a kept copy.
    QFETCH(QString, folder);
    QVERIFY(QFile::link(m_files, m_top + QStringLiteral("/songs")));
    QVERIFY(QFile::link(m_place, m_top + QStringLiteral("/one")));
    QVERIFY(QDir().mkpath(m_top + QStringLiteral("/files")));
    QVERIFY(QFile::link(m_place, m_top + QStringLiteral("/files/one")));
    const QString in = m_top + folder;
    const QString copy = in + QStringLiteral("/0123456789abcdef.flac");
    QVERIFY(QFile::exists(copy));
    QVERIFY(!remote::claimsRemote(copy));
    for (const QString &path : { copy, in + QStringLiteral("/new.flac"), in + QStringLiteral("/not/there/yet.flac") }) {
        QVERIFY2(remote::leadsToKeptCopy(path), qPrintable(path));
        QVERIFY2(remote::liesInKeptCopies(path), qPrintable(path));
    }

    const WriteResult written = writeTags(copy, titled());
    QCOMPARE(int(written.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(written.problems, QStringList { kWords });
    int calls = 0;
    TagUndo undo(m_top + QStringLiteral("/undo"));
    undo.begin(QStringLiteral("Edit"));
    undo.write(copy, titled(), [&calls](const QString &, const TagChanges &) {
        ++calls;
        return WriteResult();
    });
    undo.end();
    const TrashMover mover = [&calls](const QString &, QString *) {
        ++calls;
        return true;
    };
    const QList<TrashOutcome> outcomes = moveFilesToTrashWith({ copy }, mover);
    QCOMPARE(outcomes.size(), 1);
    QCOMPARE(int(outcomes.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(outcomes.first().reason, kWords);
    QString where;
    QCOMPARE(int(sendToTrashWith(copy, &where, mover)), int(SendResult::NotTaken));
    QCOMPARE(calls, 0);

    ConvertJob job;
    job.source = m_mine;
    job.destination = in + QStringLiteral("/sub/out.mp3");
    job.ffmpegPath = QStringLiteral("/bin/false");
    const ConvertResult converted = convertFile(job);
    QCOMPARE(int(converted.status), int(ConvertResult::Status::InvalidJob));
    QCOMPARE(converted.message, kWords);

    OrganiseOptions options;
    options.targetRoot = m_top + QStringLiteral("/out");
    QList<PlannedMove> plan = planOrganise({ copy }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().remote && plan.first().target.isEmpty());
    // Organise makes its target clean by the text, and writes there: `songs/../files` is then the owner's own folder.
    const bool own = folder.contains(QStringLiteral(".."));
    options.targetRoot = in;
    plan = planOrganise({ m_mine }, options);
    QCOMPARE(plan.size(), 1);
    QCOMPARE(plan.first().remote, !own);
    QCOMPARE(plan.first().target.isEmpty(), !own);
    QVERIFY(!own || plan.first().target.startsWith(m_top + QStringLiteral("/files/")));

    QCOMPARE(sha(m_copy), m_sum);
    QCOMPARE(QDir(m_files).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), 1);
}

void RemoteKeptRound2Test::aLinkToOneCopy()
{
    // A write goes through a link, so tags are refused. The link itself lies in a folder of the owner's.
    const QString link = m_top + QStringLiteral("/data/music/link.flac");
    QVERIFY(QFile::link(m_copy, link));
    QVERIFY(remote::leadsToKeptCopy(link));
    QVERIFY(!remote::liesInKeptCopies(link));
    const WriteResult written = writeTags(link, titled());
    QCOMPARE(int(written.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(written.problems, QStringList { kWords });
    QCOMPARE(sha(m_copy), m_sum);
    for (const QString &path : { QString(), m_mine, m_top + QStringLiteral("/not/there.flac") }) {
        QVERIFY2(!remote::leadsToKeptCopy(path), qPrintable(path));
        QVERIFY2(!remote::liesInKeptCopies(path), qPrintable(path));
    }
}

void RemoteKeptRound2Test::hisOwnLinksStayInThePath()
{
    // The place a path leads to only decides. What is planned and written keeps the path as given, or a library with links in it would change
    // its paths.
    const QString link = m_top + QStringLiteral("/mylink");
    QVERIFY(QFile::link(m_top + QStringLiteral("/data/music"), link));
    QCOMPARE(int(writeTags(link + QStringLiteral("/mine.flac"), titled()).status), int(WriteResult::Status::Ok));
    OrganiseOptions options;
    options.useTemplate = false;
    options.targetRoot = link + QStringLiteral("/sub");
    const QList<PlannedMove> plan = planOrganise({ link + QStringLiteral("/mine.flac") }, options);
    QCOMPARE(plan.size(), 1);
    QCOMPARE(int(plan.first().status), int(PlannedMove::Status::Ready));
    QCOMPARE(plan.first().source, link + QStringLiteral("/mine.flac"));
    QCOMPARE(plan.first().target, link + QStringLiteral("/sub/mine.flac"));
}

void RemoteKeptRound2Test::noTemplateLeadsIntoThem_data()
{
    QTest::addColumn<QString>("root");
    QTest::addColumn<QString>("folders"); // what the template puts between
    QTest::addColumn<bool>("into");
    const QString end = QStringLiteral("\\files\\");
    QTest::newRow("by its text") << QStringLiteral("/data/remote") << QStringLiteral("kept\\") + kHash + end << true;
    QTest::newRow("through a link") << QString() << QStringLiteral("one") + end << true;
    QTest::newRow("a name that is no such hash") << QStringLiteral("/data/remote") << QStringLiteral("kept\\") + kHash.left(63) + end << false;
}
void RemoteKeptRound2Test::noTemplateLeadsIntoThem()
{
    // The target folder is the owner's own, and the template goes on into files/. With "replace" and "delete what is replaced" a copy was
    // deleted that way. It is refused with the guard's words, not as a file that is not found.
    QFETCH(QString, root);
    QFETCH(QString, folders);
    QFETCH(bool, into);
    QVERIFY(QFile::link(m_place, m_top + QStringLiteral("/one")));
    OrganiseOptions options;
    options.targetRoot = m_top + root;
    options.namingTemplate = Template::parse(folders + QStringLiteral("0123456789abcdef"));
    QVERIFY(options.namingTemplate.isValid());
    options.replaceExisting = true;
    options.replaced = OrganiseOptions::Replaced::Delete;
    const QList<PlannedMove> plan = planOrganise({ m_mine }, options);
    QCOMPARE(plan.size(), 1);
    QCOMPARE(plan.first().remote, into);
    QCOMPARE(plan.first().target.isEmpty(), into);
    QCOMPARE(int(plan.first().status), int(into ? PlannedMove::Status::NotFound : PlannedMove::Status::Ready));
    if (!into)
        return;
    const auto report = executeOrganise(plan, options);
    QCOMPARE(report.outcomes.size(), 1);
    QCOMPARE(int(report.outcomes.first().status), int(MoveOutcome::Status::Skipped));
    QCOMPARE(report.outcomes.first().message, kWords);
    QVERIFY(QFile::exists(m_mine));
    QCOMPARE(sha(m_copy), m_sum);
}

void RemoteKeptRound2Test::noLibraryIsMadeAmongThem()
{
    // Opening a library makes its file, and removes half-made copies beside it.
    QVERIFY(QFile::link(m_files, m_top + QStringLiteral("/songs")));
    QString error;
    QVERIFY(!Library::open(m_top + QStringLiteral("/songs/library.db"), &error));
    QCOMPARE(error, kWords);
    QVERIFY(!QFile::exists(m_files + QStringLiteral("/library.db")));
}

QTEST_GUILESS_MAIN(RemoteKeptRound2Test)
#include "tst_remote_kept_r2.moc"
