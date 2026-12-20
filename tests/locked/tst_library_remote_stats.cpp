// N-5b review (proposed lock): RM-READ for the library's look-ups by path, and PS-COUNT for a
// remote song. A Navidrome path folds, as a file path, onto <working
// folder>/navidrome:/<key>/song/<id> (QFileInfo makes it absolute, cleanPath takes `..` away), and
// a song id is the server's string, kept as it is (RM-URI), so `../` in it reaches any file. Since
// N-5b a remote song that plays to its end, or is skipped, is counted by the player; the library
// must count nothing for it, and must never find a local track for a remote path.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "library/library.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// The working folder is the test's own, and is put back however the test ends.
struct InFolder {
    QString was = QDir::currentPath();
    explicit InFolder(const QString &path) { QDir::setCurrent(path); }
    ~InFolder() { QDir::setCurrent(was); }
};

struct Files {
    QTemporaryDir dir;
    QDateTime t0 = QDateTime(QDate(2026, 12, 19), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<Library> library;
    QString work; // the program's working folder
    QString a; // a library file anywhere
    QString folded; // a library file at the place a plain remote path folds to

    Files()
        : library(Library::open(dir.path() + s(u"/library.db")))
    {
        work = dir.path() + s(u"/work");
        QDir().mkpath(dir.path() + s(u"/music"));
        QDir().mkpath(work + s(u"/navidrome:/n1/song"));
        a = put(dir.path() + s(u"/music/a.flac"));
        folded = put(work + s(u"/navidrome:/n1/song/x.flac"));
        for (const QString &p : { a, folded })
            if (library->addFile(p, s(u"Music"), t0) == 0)
                QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
    }
    QString put(const QString &target)
    {
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA) + s(u"/tags/basic.flac"), target))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        return target;
    }
    // A remote path whose song id climbs from the folded place to `file`.
    QString climbingTo(const QString &file) const
    {
        return s(u"navidrome://n1/song/")
            + QDir(work + s(u"/navidrome:/n1/song")).relativeFilePath(file);
    }
    LibraryTrack track(const QString &path) const { return *library->trackByPath(path); }
};

bool foldsOnto(const QString &remote, const QString &file)
{
    return QDir::cleanPath(QFileInfo(remote).absoluteFilePath()) == file;
}

}

class LibraryRemoteStatsTest : public QObject {
    Q_OBJECT
private slots:
    void aRemotePathIsCountedForNoLocalTrack();
    void aRemotePathFindsNoLocalTrack();
};

void LibraryRemoteStatsTest::aRemotePathIsCountedForNoLocalTrack()
{
    Files f;
    const InFolder in(f.work);
    const QString plain = s(u"navidrome://n1/song/x.flac");
    const QString climbing = f.climbingTo(f.a);
    // The case is real: as file paths, both fold onto a library track.
    QVERIFY(foldsOnto(plain, f.folded));
    QVERIFY(foldsOnto(climbing, f.a));
    QSignalSpy updated(f.library.get(), &Library::tracksUpdated);
    QSignalSpy failed(f.library.get(), &Library::failed);
    // Nothing is counted, and nothing is given back to be offered again (PendingPlays would keep
    // it).
    const QList<PlayRecord> back = f.library->recordPlays(
        { { plain, f.t0.addSecs(10), false }, { climbing, f.t0.addSecs(11), false },
            { plain, f.t0.addSecs(12), true }, { climbing, f.t0.addSecs(13), true } });
    QVERIFY(back.isEmpty());
    QCOMPARE(failed.size(), 0);
    QCOMPARE(updated.size(), 0);
    for (const QString &p : { f.a, f.folded }) {
        QCOMPARE(f.track(p).playCount, 0);
        QCOMPARE(f.track(p).skipCount, 0);
        QVERIFY(!f.track(p).lastPlayed.isValid());
    }
    // A local file's own play still counts.
    QVERIFY(f.library->recordPlays({ { f.a, f.t0.addSecs(20), false } }).isEmpty());
    QCOMPARE(f.track(f.a).playCount, 1);
}

void LibraryRemoteStatsTest::aRemotePathFindsNoLocalTrack()
{
    // PS-TITLE reads the playing track by its path: a remote song is never shown as a local file.
    Files f;
    const InFolder in(f.work);
    for (const QString &remote : { s(u"navidrome://n1/song/x.flac"), f.climbingTo(f.a),
             s(u"NAVIDROME://n1/song/x.flac"), s(u"navidrome%3A//n1/song/x.flac") }) {
        const auto look = f.library->readTrackByPath(remote);
        QVERIFY2(!look.failed(), qPrintable(remote));
        QVERIFY2(!look.value().has_value(), qPrintable(remote));
        QVERIFY2(!f.library->trackByPath(remote).has_value(), qPrintable(remote));
    }
    QVERIFY(f.library->trackByPath(f.a).has_value());
}

QTEST_GUILESS_MAIN(LibraryRemoteStatsTest)
#include "tst_library_remote_stats.moc"
