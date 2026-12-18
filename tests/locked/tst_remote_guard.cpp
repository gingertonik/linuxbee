// LOCKED ACCEPTANCE TEST (N-3: no write path of linuxBee touches anything for a remote track). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-GUARD). Design: logs/design-14-navidrome.md §2. The danger it
// locks: a remote path, `navidrome://k1/song/s1.flac`, made "clean" by the path code becomes the relative
// path `navidrome:/k1/song/s1.flac`, which names a real file under the current folder. This test plants
// exactly that file (a copy of a fixture) and makes the current folder its own; every row then checks
// that the planted file is untouched, so a missing guard shows as a changed, moved, trashed or converted
// file, not only as a wrong status.
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "convert/converter.h"
#include "files/trash.h"
#include "organise/organiser.h"
#include "playlists/playliststore.h"
#include "remote/remote.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

const QString kWords = QStringLiteral("Tracks on Navidrome cannot be changed here: their files are on the server.");

QByteArray sha(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
}

}

class RemoteGuardTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void writeTagsRefuses();
    void undoRecordsNothing();
    void organisePlansNothing();
    void theTrashTakesNothing();
    void convertMakesNothing();
    void aLocalPlaylistTakesNoRemoteTrack();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_oldCurrent;
    QString m_uri = QStringLiteral("navidrome://k1/song/s1.flac");
    QString m_planted; // what the cleaned remote path would name
    QByteArray m_sum;
    bool plantedIsIntact() const { return QFile::exists(m_planted) && sha(m_planted) == m_sum; }
};

void RemoteGuardTest::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_oldCurrent = QDir::currentPath();
    QVERIFY(QDir::setCurrent(m_dir->path()));
    QVERIFY(QDir().mkpath(QStringLiteral("navidrome:/k1/song")));
    m_planted = QDir(m_dir->path()).absoluteFilePath(QStringLiteral("navidrome:/k1/song/s1.flac"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), m_planted));
    QVERIFY(QFile::setPermissions(m_planted, QFile::ReadOwner | QFile::WriteOwner));
    m_sum = sha(m_planted);
    QVERIFY(!m_sum.isEmpty());
    QVERIFY(remote::isRemote(m_uri));
}

void RemoteGuardTest::cleanup()
{
    QDir::setCurrent(m_oldCurrent);
    m_dir.reset();
}

void RemoteGuardTest::writeTagsRefuses()
{
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    const WriteResult result = writeTags(m_uri, change);
    QCOMPARE(int(result.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(result.problems, QStringList { kWords });
    QVERIFY(plantedIsIntact());
    // Every way of asking: with options, with pictures, a rating.
    TagChanges pictures;
    pictures.pictures = QList<Picture> {};
    QCOMPARE(int(writeTags(m_uri, pictures, WriteOptions {}).status), int(WriteResult::Status::NotWritable));
    TagChanges rating;
    rating.fields.insert(QStringLiteral("Rating"), { QStringLiteral("4") });
    QCOMPARE(int(writeTags(m_uri, rating).status), int(WriteResult::Status::NotWritable));
    QVERIFY(plantedIsIntact());
}

void RemoteGuardTest::undoRecordsNothing()
{
    TagUndo undo(m_dir->filePath(QStringLiteral("undo")));
    int calls = 0;
    const TagUndo::Writer writer = [&calls](const QString &, const TagChanges &) {
        ++calls;
        WriteResult ok;
        ok.status = WriteResult::Status::Ok;
        return ok;
    };
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("changed") });
    undo.begin(QStringLiteral("Edit"));
    const WriteResult result = undo.write(m_uri, change, writer);
    undo.end();
    QCOMPARE(int(result.status), int(WriteResult::Status::NotWritable));
    QCOMPARE(result.problems, QStringList { kWords });
    QCOMPARE(calls, 0); // the writer was never asked
    QVERIFY(undo.paths().isEmpty());
    QVERIFY(plantedIsIntact());
}

void RemoteGuardTest::organisePlansNothing()
{
    OrganiseOptions options;
    options.targetRoot = m_dir->filePath(QStringLiteral("out"));
    const QList<PlannedMove> plan = planOrganise({ m_uri }, options);
    QCOMPARE(plan.size(), 1);
    QVERIFY(plan.first().remote);
    QCOMPARE(int(plan.first().status), int(PlannedMove::Status::NotFound));
    QCOMPARE(plan.first().source, m_uri); // kept as given, not made "clean"
    QVERIFY(plan.first().target.isEmpty());
    QVERIFY(!QDir(options.targetRoot).exists());
    QVERIFY(plantedIsIntact());
}

void RemoteGuardTest::theTrashTakesNothing()
{
    int calls = 0;
    const TrashMover mover = [&calls](const QString &, QString *) {
        ++calls;
        return true;
    };
    const QList<TrashOutcome> outcomes = moveFilesToTrashWith({ m_uri }, mover);
    QCOMPARE(outcomes.size(), 1);
    QCOMPARE(int(outcomes.first().status), int(TrashOutcome::Status::Refused));
    QCOMPARE(outcomes.first().path, m_uri);
    QCOMPARE(outcomes.first().reason, kWords);
    QString where;
    QCOMPARE(int(sendToTrashWith(m_uri, &where, mover)), int(SendResult::NotTaken));
    QCOMPARE(calls, 0);
    QVERIFY(plantedIsIntact());
}

void RemoteGuardTest::convertMakesNothing()
{
    // An "ffmpeg" that only leaves a mark that it was started.
    const QString mark = m_dir->filePath(QStringLiteral("ffmpeg-ran"));
    const QString fake = m_dir->filePath(QStringLiteral("fake-ffmpeg"));
    QFile s(fake);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write(QStringLiteral("#!/bin/sh\ntouch '%1'\nexit 1\n").arg(mark).toUtf8());
    s.close();
    QVERIFY(s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    ConvertJob job;
    job.source = m_uri;
    job.destination = m_dir->filePath(QStringLiteral("out.mp3"));
    job.ffmpegPath = fake;
    const ConvertResult result = convertFile(job);
    QCOMPARE(int(result.status), int(ConvertResult::Status::InvalidJob));
    QCOMPARE(result.message, kWords);
    QVERIFY(!QFile::exists(mark));
    QVERIFY(!QFile::exists(job.destination));
    QVERIFY(plantedIsIntact());
}

void RemoteGuardTest::aLocalPlaylistTakesNoRemoteTrack()
{
    PlaylistStore store(m_dir->filePath(QStringLiteral("playlists")));
    QString error;
    const QString id = store.create(QStringLiteral("Mix"), {}, &error);
    QVERIFY2(!id.isEmpty(), qPrintable(error));
    const QString local = m_dir->filePath(QStringLiteral("local.flac"));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), local));
    QCOMPARE(store.append(id, { local, m_uri }), 1); // the local one only
    QCOMPARE(store.tracks(id), QStringList { local });
    QVERIFY(!store.setTracks(id, { m_uri, local })); // refused whole
    QCOMPARE(store.tracks(id), QStringList { local });
    QVERIFY(plantedIsIntact());
}

QTEST_MAIN(RemoteGuardTest)
#include "tst_remote_guard.moc"
