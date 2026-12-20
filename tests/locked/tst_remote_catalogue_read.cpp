// LOCKED ACCEPTANCE TEST (N-5b: a song read from a catalogue, from any thread, waiting out a writer). Written
// by the planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A
// test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAY: readCatalogueTrack). The proof of N-5b found reads during a
// sync coming back empty, rarely (16 of 51,200: SQLite's "database is locked"), so that a song loaded mid-sync
// said it was not in the catalogue. Here a writer holds the catalogue exclusively for 500 ms; a read from
// another thread must wait it out, and find the song.
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <optional>
#include <thread>

#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// A catalogue of the fake's five songs, synced into `path`.
bool synced(FakeSubsonic &fake, const QString &path)
{
    if (!fake.listen())
        return false;
    fake.fill(5);
    Catalogue catalogue;
    if (!catalogue.open(path, s(u"n1"), nullptr))
        return false;
    Sync sync({ s(u"n1"), fake.url(), fake.key }, &catalogue);
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QElapsedTimer t;
    t.start();
    while (!report && t.elapsed() < 30000)
        QTest::qWait(10);
    return report && report->completed;
}

}

class RemoteCatalogueReadTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aSongIsReadAsTheCatalogueHoldsIt();
    void nothingIsMadeOrFoundWhereThereIsNothing();
    void aReadWaitsOutAWriter();
    void aReadGivesUpAfterTwoSeconds();
};

void RemoteCatalogueReadTest::aSongIsReadAsTheCatalogueHoldsIt()
{
    // RM-PLAY, RM-TRACK: as Catalogue::track gives it, from another thread too.
    QTemporaryDir dir;
    const QString path = dir.filePath(s(u"remote.db"));
    FakeSubsonic fake;
    QVERIFY(synced(fake, path));
    Catalogue catalogue;
    QVERIFY(catalogue.open(path, s(u"n1"), nullptr));
    const std::optional<LibraryTrack> expected = catalogue.track(s(u"s1"));
    QVERIFY(expected.has_value());
    std::optional<LibraryTrack> got;
    std::thread other([&] { got = readCatalogueTrack(path, s(u"n1"), s(u"s1")); });
    other.join();
    QVERIFY(got.has_value());
    QCOMPARE(got->path, expected->path);
    QCOMPARE(got->tags.fields, expected->tags.fields);
    QCOMPARE(got->tags.audio.durationMs, expected->tags.audio.durationMs);
}

void RemoteCatalogueReadTest::nothingIsMadeOrFoundWhereThereIsNothing()
{
    // RM-PLAY: a song the catalogue does not hold, and a catalogue that is not there (never made by reading).
    QTemporaryDir dir;
    const QString path = dir.filePath(s(u"remote.db"));
    FakeSubsonic fake;
    QVERIFY(synced(fake, path));
    QVERIFY(!readCatalogueTrack(path, s(u"n1"), s(u"s99")).has_value());
    const QString none = dir.filePath(s(u"none/remote.db"));
    QVERIFY(!readCatalogueTrack(none, s(u"n1"), s(u"s1")).has_value());
    QVERIFY(!QFileInfo::exists(none));
    QVERIFY(!QFileInfo::exists(dir.filePath(s(u"none"))));
}

void RemoteCatalogueReadTest::aReadWaitsOutAWriter()
{
    // RM-PLAY: a writer holds the catalogue exclusively (as a sync's store does) for 500 ms; a read started
    // during it, on another thread, waits and finds the song.
    QTemporaryDir dir;
    const QString path = dir.filePath(s(u"remote.db"));
    FakeSubsonic fake;
    QVERIFY(synced(fake, path));
    {
        QSqlDatabase writer = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"writer"));
        writer.setDatabaseName(path);
        QVERIFY(writer.open());
        QSqlQuery q(writer);
        QVERIFY(q.exec(s(u"BEGIN EXCLUSIVE")));
        QVERIFY(q.exec(s(u"UPDATE songs SET title = title")));
        std::atomic<bool> done { false };
        std::optional<LibraryTrack> got;
        QElapsedTimer clock;
        clock.start();
        std::thread reader([&] {
            got = readCatalogueTrack(path, s(u"n1"), s(u"s2"));
            done = true;
        });
        QTest::qWait(500);
        const bool gaveUpEarly = done; // looked at here, checked once the reader is joined
        const bool committed = q.exec(s(u"COMMIT"));
        reader.join();
        QVERIFY(committed);
        QVERIFY2(!gaveUpEarly, "the read ended while the writer held the catalogue");
        QVERIFY2(got.has_value(), "the read gave up while the writer held the catalogue");
        QVERIFY(clock.elapsed() >= 450);
        writer.close();
    }
    QSqlDatabase::removeDatabase(s(u"writer"));
}

void RemoteCatalogueReadTest::aReadGivesUpAfterTwoSeconds()
{
    // RM-PLAY (round 2): the wait is 2 s, not the database driver's own (Qt's is 5 s): a writer holding the
    // catalogue for 3.5 s makes a read give up, finding nothing, after about 2 s, so the engine's thread is
    // never held longer.
    QTemporaryDir dir;
    const QString path = dir.filePath(s(u"remote.db"));
    FakeSubsonic fake;
    QVERIFY(synced(fake, path));
    {
        QSqlDatabase writer = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"writer2"));
        writer.setDatabaseName(path);
        QVERIFY(writer.open());
        QSqlQuery q(writer);
        QVERIFY(q.exec(s(u"BEGIN EXCLUSIVE")));
        QVERIFY(q.exec(s(u"UPDATE songs SET title = title")));
        std::optional<LibraryTrack> got;
        qint64 took = -1;
        std::thread reader([&] {
            QElapsedTimer t;
            t.start();
            got = readCatalogueTrack(path, s(u"n1"), s(u"s2"));
            took = t.elapsed();
        });
        QTest::qWait(3500);
        const bool committed = q.exec(s(u"COMMIT"));
        reader.join();
        QVERIFY(committed);
        QVERIFY2(!got.has_value(), qPrintable(QString::number(took)));
        QVERIFY2(took >= 1500 && took <= 3200, qPrintable(QString::number(took)));
        writer.close();
    }
    QSqlDatabase::removeDatabase(s(u"writer2"));
}

QTEST_MAIN(RemoteCatalogueReadTest)
#include "tst_remote_catalogue_read.moc"
