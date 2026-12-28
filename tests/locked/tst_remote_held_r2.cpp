// LOCKED ACCEPTANCE TEST (HELD-START round 2: what the catalogue waits for, and what loses it its file). The rows on the
// commit, the waits and the empty node are the reviewer's proposal, the rest the planner's; not the builder's. The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-HELD). Every request goes to the fake.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <atomic>
#include <cerrno>
#include <dlfcn.h>
#include <sys/types.h>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

#include "remote/remote.h"
#include "support/fakesubsonic.h"

// SQLite writes a file by pwrite64. While g_full is set the drive has no room.
static std::atomic<bool> g_full { false };
static std::atomic<int> g_refused { 0 };
extern "C" __attribute__((visibility("default"))) ssize_t fullPwrite(int fd, const void *from, std::size_t size, off_t at) __asm__("pwrite64");
extern "C" ssize_t fullPwrite(int fd, const void *from, std::size_t size, off_t at)
{
    using Real = ssize_t (*)(int, const void *, std::size_t, off_t);
    static const Real real = reinterpret_cast<Real>(::dlsym(RTLD_NEXT, "pwrite64"));
    if (g_full) {
        ++g_refused;
        errno = ENOSPC;
        return -1;
    }
    return real(fd, from, size, at);
}

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// Another program holds the file: "IMMEDIATE", it writes, and others may read; "EXCLUSIVE", nobody else may.
struct Holder {
    Holder(const QString &path, const QString &how)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"holder"));
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(s(u"BEGIN ") + how);
    }
    ~Holder()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(s(u"holder"), false);
            QSqlQuery(db).exec(s(u"ROLLBACK"));
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"holder"));
    }
    bool ok = false;
};

struct Rig {
    QTemporaryDir dir;
    FakeSubsonic fake;
    QString path = dir.filePath(s(u"remote.db"));

    std::optional<SyncReport> sync(Catalogue *catalogue, const std::function<void()> &started = {})
    {
        Sync run({ s(u"n1"), fake.url(), fake.key }, catalogue);
        std::optional<SyncReport> report;
        QObject::connect(&run, &Sync::finished, &run, [&report](const SyncReport &r) { report = r; });
        run.start();
        if (started)
            started();
        QElapsedTimer t;
        t.start();
        while (!report && t.elapsed() < 30000)
            QTest::qWait(10);
        return report;
    }
    bool start()
    {
        if (!fake.listen())
            return false;
        fake.fill(5);
        Catalogue catalogue;
        if (!catalogue.open(path, s(u"n1"), nullptr))
            return false;
        const auto report = sync(&catalogue);
        return report && report->completed && !report->notStored;
    }
};

}

class RemoteHeldR2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aShortReadIsNotAnotherProgram()
    {
        // A song's tags are read on the player's threads, on a connection of their own, some tenths of a millisecond each. canWrite() that meets one
        // waits for it; it is not "in use by another program".
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        std::atomic<bool> stop { false };
        std::thread reader([&] {
            while (!stop)
                readCatalogueTrack(r.path, s(u"n1"), s(u"s1"));
        });
        int no = 0;
        for (int i = 0; i < 300; ++i) {
            no += catalogue.canWrite() ? 0 : 1;
            QTest::qSleep(1);
        }
        stop = true;
        reader.join();
        QCOMPARE(no, 0);
    }

    void aReaderAtTheStoreCostsHalfASecondHoweverManySongs()
    {
        // 20,000 songs do not fit SQLite's cache: pages written out before the commit need the file whole, and with a reader there each row waited
        // half a second anew. One wait, at the commit; nothing stored, and said so.
        Rig r;
        QVERIFY(r.start());
        r.fake.fill(20000);
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"reader"));
        db.setDatabaseName(r.path);
        QVERIFY(db.open());
        qint64 longest = 0;
        {
            QSqlQuery read(db);
            QVERIFY(read.exec(s(u"BEGIN")) && read.exec(s(u"SELECT id FROM songs")) && read.next());

            QElapsedTimer pass;
            QTimer beat;
            QObject::connect(&beat, &QTimer::timeout, &beat, [&] {
                longest = std::max(longest, pass.elapsed());
                pass.restart();
            });
            pass.start();
            beat.start(5);
            const auto report = r.sync(&catalogue);
            longest = std::max(longest, pass.elapsed());
            QVERIFY(report && !report->completed);
            QVERIFY(report->notStored);
            read.exec(s(u"ROLLBACK"));
        }
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(s(u"reader"));
        QVERIFY2(longest < 4000, qPrintable(QString::number(longest)));
        QCOMPARE(catalogue.songCount(), 5);
    }

    void aFileTrulyHeldIsSoonSaid()
    {
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        const Holder held(r.path, s(u"IMMEDIATE"));
        QVERIFY(held.ok);
        QElapsedTimer t;
        t.start();
        QVERIFY(!catalogue.canWrite());
        QVERIFY2(t.elapsed() < 300, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Held);
        QCOMPARE(catalogue.songCount(), 5);
    }

    void aReaderAloneAtTheCommitIsHeld()
    {
        // Another program only reads: the store can be begun, and not ended. That is "in use", stores nothing, and loses nothing.
        Rig r;
        QVERIFY(r.start());
        r.fake.fill(7);
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        {
            const Holder reader(r.path, s(u"DEFERRED"));
            QVERIFY(reader.ok);
            QSqlQuery read(QSqlDatabase::database(s(u"holder"), false));
            QVERIFY(read.exec(s(u"SELECT id FROM songs")) && read.next());
            const auto report = r.sync(&catalogue);
            QVERIFY(report && !report->completed);
            QVERIFY(report->notStored);
            QCOMPARE(report->refused, Catalogue::heldWords());
            QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Held);
            QCOMPARE(catalogue.songCount(), 5);
            read.finish();
        }
        const auto again = r.sync(&catalogue);
        QVERIFY(again && again->completed);
        QCOMPARE(catalogue.songCount(), 7);
    }

    void aFullDriveLosesNoFile()
    {
        // RM-HELD: a full drive is no lost file: nothing is stored, the catalogue stays open and is read, and with room it stores again.
        Rig r;
        QVERIFY(r.start());
        r.fake.fill(400);
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        g_refused = 0;
        g_full = true;
        const auto report = r.sync(&catalogue);
        g_full = false;
        QVERIFY(g_refused > 0); // it was SQLite that was refused
        QVERIFY(report && !report->completed && !report->notStored);
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::None);
        QCOMPARE(catalogue.songCount(), 5);
        QCOMPARE(catalogue.tracks().size(), 5);
        const auto again = r.sync(&catalogue);
        QVERIFY(again && again->completed);
        QCOMPARE(catalogue.songCount(), 400);
    }

    void aFolderThatIsGoneIsFoundByTheLook()
    {
        // SQLite goes on with a file that has no path any more, and would store a whole sync into it. canWrite() asks for the path.
        Rig r;
        QVERIFY(r.start());
        const QString file = r.dir.filePath(s(u"place/remote.db"));
        QVERIFY(QDir(r.dir.path()).mkpath(s(u"place")) && QFile::rename(r.path, file));
        Catalogue catalogue;
        QVERIFY(catalogue.open(file, s(u"n1"), nullptr));
        QVERIFY(catalogue.canWrite());
        QVERIFY(QDir(r.dir.path()).rename(s(u"place"), s(u"aside")));
        QVERIFY(!catalogue.canWrite());
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Lost);
        QVERIFY(!QFileInfo::exists(file));
    }

    void anOpenWaitsATenthOfASecond()
    {
        // The window opens a file at its start and at each look. One held whole costs it a tenth of a second there, not a half. An open one waits
        // half a second for a read, as before: that keeps a list on show.
        Rig r;
        QVERIFY(r.start());
        Catalogue open;
        QVERIFY(open.open(r.path, s(u"n1"), nullptr));
        const Holder held(r.path, s(u"EXCLUSIVE"));
        QVERIFY(held.ok);
        QElapsedTimer t;
        t.start();
        Catalogue catalogue;
        QString error;
        QVERIFY(!catalogue.open(r.path, s(u"n1"), &error));
        const qint64 took = t.restart();
        QCOMPARE(error, Catalogue::heldWords());
        QVERIFY2(took >= 60 && took < 350, qPrintable(QString::number(took)));
        QCOMPARE(open.songCount(), 0);
        QCOMPARE(open.trouble(), Catalogue::Trouble::Held);
        const qint64 read = t.elapsed();
        QVERIFY2(read >= 400, qPrintable(QString::number(read)));
    }
};

QTEST_GUILESS_MAIN(RemoteHeldR2Test)
#include "tst_remote_held_r2.moc"
