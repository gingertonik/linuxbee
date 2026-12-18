// LOCKED ACCEPTANCE TEST (N-3 round 2: every spelling of the navidrome scheme, and the three destinations).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-GUARD, round 2). The review: logs/review-fix-n3-review.md. Any
// text whose scheme is `navidrome` (in any case, however percent-encoded, well-formed or not) is remote, and
// every guard refuses it before the path is looked at. The current folder is this test's own, and holds a
// real file at every place such a text names once the path code has "cleaned" it; after every row the whole
// folder must be byte for byte as it was, with no file or folder added or removed.
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMap>
#include <QTemporaryDir>
#include <QtTest>

#include "convert/converter.h"
#include "files/trash.h"
#include "library/library.h"
#include "organise/organiser.h"
#include "playlists/playliststore.h"
#include "remote/remote.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

const QString kWords = QStringLiteral("Tracks on Navidrome cannot be changed here: their files are on the server.");

// Every spelling the review found passing round 1's guards, each with the file the operating system
// resolves it to under the current folder (planted by init()).
struct Spelling {
    const char *text;
    const char *planted; // a file, or a folder of music when it ends in '/'
};
const Spelling kSpellings[] = {
    { "navidrome://k1/song", "navidrome:/k1/song/" }, // no id
    { "navidrome://k1/song/", "navidrome:/k1/song/" }, // an empty id
    { "NAVIDROME://k1/song/x", "NAVIDROME:/k1/song/x" }, // schemes have no case
    { "Navidrome://k1/song/x", "Navidrome:/k1/song/x" },
    { "navidrome:/k1/song/x", "navidrome:/k1/song/x" }, // the cleaned form itself
    { "navidrome:k1/song/x", "navidrome:k1/song/x" },
    { "navidrome:///k1/song/x", "navidrome:/k1/song/x" }, // an empty key
    { "navidrome://k1//song/x", "navidrome:/k1/song/x" },
    { "navidrome://k1/../k1/song/x", "navidrome:/k1/song/x" },
    { "navidrome%3A//k1/song/x", "navidrome%3A/k1/song/x" }, // percent-encoded
    { "NaviDrome%3a//k1/song/x", "NaviDrome%3a/k1/song/x" },
    { "navidrome%253A//k1/song/x", "navidrome%253A/k1/song/x" }, // encoded twice
};

QByteArray sha(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
}

// Every file (with its sha256) and folder under `root`, links not followed.
QMap<QString, QByteArray> tree(const QString &root)
{
    QMap<QString, QByteArray> out;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info = it.fileInfo();
        out.insert(QDir(root).relativeFilePath(path), info.isDir() ? QByteArray("folder") : sha(path));
    }
    return out;
}

bool plant(const QString &root, const QString &relative)
{
    const QString fixture = QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac");
    if (relative.endsWith(QLatin1Char('/'))) {
        const QString folder = root + QLatin1Char('/') + relative;
        if (!QDir().mkpath(folder))
            return false;
        for (const char *name : { "real.flac", "s1.flac" })
            if (!QFile::exists(folder + QLatin1String(name)) && !QFile::copy(fixture, folder + QLatin1String(name)))
                return false;
        return true;
    }
    const QString file = root + QLatin1Char('/') + relative;
    if (!QDir().mkpath(QFileInfo(file).path()))
        return false;
    if (!QFile::exists(file) && !QFile::copy(fixture, file))
        return false;
    return QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner);
}

}

class RemoteGuardRound2Test : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void theSchemeInAnyFormIsRemote();
    void localPathsStayLocal();
    void everyEntryRefusesEverySpelling_data();
    void everyEntryRefusesEverySpelling();
    void theDestinationsAreGuarded_data();
    void theDestinationsAreGuarded();

private:
    std::unique_ptr<QTemporaryDir> m_cwd; // the current folder, holding the planted files
    std::unique_ptr<QTemporaryDir> m_else; // everything the rows make for themselves
    QString m_oldCurrent;
    QMap<QString, QByteArray> m_before;
    QString m_local; // a real local file, outside the current folder
    QString m_fakeFfmpeg, m_mark;
};

void RemoteGuardRound2Test::init()
{
    m_cwd = std::make_unique<QTemporaryDir>();
    m_else = std::make_unique<QTemporaryDir>();
    QVERIFY(m_cwd->isValid() && m_else->isValid());
    m_oldCurrent = QDir::currentPath();
    QVERIFY(QDir::setCurrent(m_cwd->path()));
    for (const Spelling &s : kSpellings)
        QVERIFY2(plant(m_cwd->path(), QString::fromLatin1(s.planted)), s.planted);
    QVERIFY(plant(m_cwd->path(), QStringLiteral("navidrome:/k1/song/sub/"))); // a destination folder's file
    m_before = tree(m_cwd->path());
    QVERIFY(m_before.size() >= 12);
    m_local = m_else->filePath(QStringLiteral("local.flac"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), m_local));
    QVERIFY(QFile::setPermissions(m_local, QFile::ReadOwner | QFile::WriteOwner));
    // An "ffmpeg" that only leaves a mark that it was started.
    m_mark = m_else->filePath(QStringLiteral("ffmpeg-ran"));
    m_fakeFfmpeg = m_else->filePath(QStringLiteral("fake-ffmpeg"));
    QFile s(m_fakeFfmpeg);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write(QStringLiteral("#!/bin/sh\ntouch '%1'\nexit 1\n").arg(m_mark).toUtf8());
    s.close();
    QVERIFY(s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

void RemoteGuardRound2Test::cleanup()
{
    QDir::setCurrent(m_oldCurrent);
    m_cwd.reset();
    m_else.reset();
}

void RemoteGuardRound2Test::theSchemeInAnyFormIsRemote()
{
    for (const Spelling &s : kSpellings)
        QVERIFY2(remote::claimsRemote(QString::fromLatin1(s.text)), s.text);
    QVERIFY(remote::claimsRemote(QStringLiteral("navidrome://k1/song/s1.flac"))); // a track, too
    QVERIFY(remote::claimsRemote(QStringLiteral("navidrome:")));
    // A well-formed track is still the only thing isRemote calls one (N-1, unchanged).
    QVERIFY(!remote::isRemote(QStringLiteral("NAVIDROME://k1/song/x")));
    // Not the scheme: local paths, other schemes, and text that only mentions it.
    for (const char *text : { "./navidrome:/k1/song/x", "/srv/music/navidrome:/k1/song/x", "navidrome-files/x",
             "file:///navidrome:/x", " navidrome://k1/song/x", "x/navidrome://k1/song/x", "", "navidrome",
             "navidrom://k1/song/x" })
        QVERIFY2(!remote::claimsRemote(QString::fromLatin1(text)), text);
}

void RemoteGuardRound2Test::localPathsStayLocal()
{
    // A real local folder named `navidrome:` is reached by its absolute path, or by `./`: RM-GUARD round 2
    // refuses only the scheme, never a local path (L-PATH: local paths in linuxBee are absolute).
    const QString absolute = QDir(m_cwd->path()).absoluteFilePath(QStringLiteral("navidrome:/k1/song/real.flac"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("local") });
    QCOMPARE(int(writeTags(absolute, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(int(writeTags(QStringLiteral("./navidrome:/k1/song/s1.flac"), change).status), int(WriteResult::Status::Ok));
}

void RemoteGuardRound2Test::everyEntryRefusesEverySpelling_data()
{
    QTest::addColumn<QString>("text");
    for (const Spelling &s : kSpellings)
        QTest::newRow(s.text) << QString::fromLatin1(s.text);
}

void RemoteGuardRound2Test::everyEntryRefusesEverySpelling()
{
    QFETCH(QString, text);
    // Saving tags.
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    const WriteResult saved = writeTags(text, change);
    QCOMPARE(int(saved.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(saved.problems, QStringList { kWords });
    // Undo: the writer is never asked, nothing is recorded.
    TagUndo undo(m_else->filePath(QStringLiteral("undo")));
    int calls = 0;
    const TagUndo::Writer writer = [&calls](const QString &, const TagChanges &) {
        ++calls;
        WriteResult ok;
        ok.status = WriteResult::Status::Ok;
        return ok;
    };
    undo.begin(QStringLiteral("Edit"));
    QCOMPARE(int(undo.write(text, change, writer).status), int(WriteResult::Status::NotWritable));
    undo.end();
    QCOMPARE(calls, 0);
    QVERIFY(undo.paths().isEmpty());
    // Organise, as a source.
    OrganiseOptions options;
    options.targetRoot = m_else->filePath(QStringLiteral("out"));
    options.useTemplate = false;
    const QList<PlannedMove> plan = planOrganise({ text }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().remote);
    QCOMPARE(int(plan.first().status), int(PlannedMove::Status::NotFound));
    QVERIFY(plan.first().target.isEmpty());
    // The trash.
    int moved = 0;
    const TrashMover mover = [&moved](const QString &, QString *) {
        ++moved;
        return true;
    };
    const QList<TrashOutcome> outcomes = moveFilesToTrashWith({ text }, mover);
    QCOMPARE(outcomes.size(), 1);
    QCOMPARE(int(outcomes.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(outcomes.first().reason, kWords);
    QString where;
    QCOMPARE(int(sendToTrashWith(text, &where, mover)), int(SendResult::NotTaken));
    QCOMPARE(moved, 0);
    // Convert, as a source.
    ConvertJob job;
    job.source = text;
    job.destination = m_else->filePath(QStringLiteral("out.mp3"));
    job.ffmpegPath = m_fakeFfmpeg;
    const ConvertResult converted = convertFile(job);
    QCOMPARE(int(converted.status), int(ConvertResult::Status::InvalidJob));
    QCOMPARE(converted.message, kWords);
    QVERIFY(!QFile::exists(m_mark));
    // A local playlist file.
    PlaylistStore store(m_else->filePath(QStringLiteral("playlists")));
    QString error;
    const QString id = store.create(QStringLiteral("Mix"), {}, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    QCOMPARE(store.append(id, { m_local, text }), 1);
    QVERIFY(!store.setTracks(id, { text, m_local }));
    QCOMPARE(store.tracks(id), QStringList { m_local });
    // And nothing under the current folder changed.
    QCOMPARE(tree(m_cwd->path()), m_before);
}

void RemoteGuardRound2Test::theDestinationsAreGuarded_data()
{
    QTest::addColumn<QString>("text");
    QTest::newRow("a track") << QStringLiteral("navidrome://k1/song/x");
    QTest::newRow("a folder of songs") << QStringLiteral("navidrome://k1/song/sub");
    QTest::newRow("no id") << QStringLiteral("navidrome://k1/song");
    QTest::newRow("uppercase") << QStringLiteral("NAVIDROME://k1/song/x");
    QTest::newRow("the cleaned form") << QStringLiteral("navidrome:/k1/song/sub");
    QTest::newRow("percent-encoded") << QStringLiteral("navidrome%3A//k1/song/x");
}

void RemoteGuardRound2Test::theDestinationsAreGuarded()
{
    // RM-GUARD round 2: the core guards where a file is written, not only what is read: a convert's
    // destination, organise's target folder, and the library's database.
    QFETCH(QString, text);
    const QByteArray localSum = sha(m_local);
    // Convert: a local source to that destination; refused before ffmpeg, nothing made.
    ConvertJob job;
    job.source = m_local;
    job.destination = text;
    job.ffmpegPath = m_fakeFfmpeg;
    job.copyTags = false;
    const ConvertResult converted = convertFile(job);
    QCOMPARE(int(converted.status), int(ConvertResult::Status::InvalidJob));
    QCOMPARE(converted.message, kWords);
    QVERIFY(!QFile::exists(m_mark));
    // Organise: a local file into that folder; every entry is planned as remote, nothing moves.
    OrganiseOptions options;
    options.targetRoot = text;
    options.useTemplate = false;
    const QList<PlannedMove> plan = planOrganise({ m_local }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().remote);
    QCOMPARE(int(plan.first().status), int(PlannedMove::Status::NotFound));
    QVERIFY(plan.first().target.isEmpty());
    const OrganiseReport report = executeOrganise(plan, options);
    QCOMPARE(report.done, 0);
    QVERIFY(QFile::exists(m_local));
    // The library's database, there or inside it.
    for (const QString &db : { text, text + QStringLiteral("/lib.db") }) {
        QString why;
        const std::unique_ptr<Library> library = Library::open(db, &why);
        QVERIFY2(!library, qPrintable(db));
        QCOMPARE(why, kWords);
    }
    QCOMPARE(sha(m_local), localSum);
    QCOMPARE(tree(m_cwd->path()), m_before);
}

QTEST_MAIN(RemoteGuardRound2Test)
#include "tst_remote_guard_r2.moc"
