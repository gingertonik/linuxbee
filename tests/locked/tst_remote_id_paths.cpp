// LOCKED ACCEPTANCE TEST (N-5b round 2: a song id is never a path). Written by the planner, not the builder.
// The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-URI as round 2 words it: a song id is opaque, never joined to a
// path nor read as one; RM-READ). The N-5b review played a remote song whose id climbed, with `../`, from where
// the URI folds as a file path (<working folder>/navidrome:/<key>/song/) to a library file, and its play and
// skip were counted on that file's row. Here every spelling of such an id (`/` and `..` plain, `%2f`, `%2e%2e`,
// the scheme in capitals or percent-encoded) reaches no local file through the library, the tag reader or the
// cover finder.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "covers/cover.h"
#include "library/library.h"
#include "tags/tagreader.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

struct InFolder {
    QString was = QDir::currentPath();
    explicit InFolder(const QString &path) { QDir::setCurrent(path); }
    ~InFolder() { QDir::setCurrent(was); }
};

struct Files {
    QTemporaryDir dir;
    QDateTime t0 = QDateTime(QDate(2026, 12, 19), QTime(12, 0), QTimeZone::UTC);
    std::unique_ptr<Library> library;
    QString work, a;

    Files()
        : library(Library::open(dir.path() + s(u"/library.db")))
    {
        work = dir.path() + s(u"/work");
        QDir().mkpath(work + s(u"/navidrome:/n1/song"));
        QDir().mkpath(dir.path() + s(u"/music"));
        a = dir.path() + s(u"/music/a.flac");
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA) + s(u"/tags/basic.flac"), a))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        // The cover finder takes a folder.jpg by its name, whatever its bytes (tst_covers does the same).
        QFile cover(dir.path() + s(u"/music/folder.jpg"));
        if (!cover.open(QIODevice::WriteOnly) || cover.write("picture") != 7)
            QTest::qFail("could not write a cover", __FILE__, __LINE__);
        cover.close();
        if (library->addFile(a, s(u"Music"), t0) == 0)
            QTest::qFail("a fixture did not go into the library", __FILE__, __LINE__);
    }

    // The id that climbs from the folded place to `a`, as a server could send it, and its other spellings.
    QStringList spellings() const
    {
        const QString id = QDir(work + s(u"/navidrome:/n1/song")).relativeFilePath(a);
        QString slashes = id;
        slashes.replace(u'/', s(u"%2f"));
        QString dots = id;
        dots.replace(s(u".."), s(u"%2e%2e"));
        QString both = slashes;
        both.replace(s(u".."), s(u"%2E%2E"));
        return { s(u"navidrome://n1/song/") + id, s(u"navidrome://n1/song/") + slashes,
            s(u"navidrome://n1/song/") + dots, s(u"navidrome://n1/song/") + both, s(u"NAVIDROME://n1/song/") + id,
            s(u"navidrome%3A//n1/song/") + id };
    }
};

}

class RemoteIdPathsTest : public QObject {
    Q_OBJECT
private slots:
    void theCaseIsReal();
    void theLibraryFindsAndCountsNothing();
    void theTagReaderReadsNoFile();
    void theCoverFinderReadsNoFile();
};

void RemoteIdPathsTest::theCaseIsReal()
{
    // The fixture: as a file path, the plain spelling folds onto the library file; that file has tags and a
    // cover, so a row below that finds nothing finds nothing because of the rule.
    Files f;
    const InFolder in(f.work);
    QCOMPARE(QDir::cleanPath(QFileInfo(f.spellings().first()).absoluteFilePath()), f.a);
    QCOMPARE(readTags(f.a).status, ReadResult::Status::Ok);
    QVERIFY(findCover(f.a).source != Cover::Source::None);
    QVERIFY(f.library->trackByPath(f.a).has_value());
}

void RemoteIdPathsTest::theLibraryFindsAndCountsNothing()
{
    // RM-URI, RM-READ, PS-COUNT (round 2): no look-up finds the file, and a play or skip changes no row.
    Files f;
    const InFolder in(f.work);
    for (const QString &remote : f.spellings()) {
        QVERIFY2(!f.library->trackByPath(remote).has_value(), qPrintable(remote));
        const QList<PlayRecord> back
            = f.library->recordPlays({ { remote, f.t0.addSecs(10), false }, { remote, f.t0.addSecs(11), true } });
        QVERIFY2(back.isEmpty(), qPrintable(remote));
    }
    const LibraryTrack t = *f.library->trackByPath(f.a);
    QCOMPARE(t.playCount, 0);
    QCOMPARE(t.skipCount, 0);
    QVERIFY(!t.lastPlayed.isValid());
}

void RemoteIdPathsTest::theTagReaderReadsNoFile()
{
    // RM-READ: a remote path is never read as a file, however its id is spelt.
    Files f;
    const InFolder in(f.work);
    for (const QString &remote : f.spellings()) {
        const ReadResult r = readTags(remote);
        QVERIFY2(r.status != ReadResult::Status::Ok, qPrintable(remote));
    }
}

void RemoteIdPathsTest::theCoverFinderReadsNoFile()
{
    // RM-READ: nor is its folder looked in for a cover.
    Files f;
    const InFolder in(f.work);
    for (const QString &remote : f.spellings())
        QVERIFY2(findCover(remote).source == Cover::Source::None, qPrintable(remote));
}

QTEST_GUILESS_MAIN(RemoteIdPathsTest)
#include "tst_remote_id_paths.moc"
