// LOCKED ACCEPTANCE TEST (HELD-START: a catalogue another program holds). Written by the planner, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is reported, with
// the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-HELD, RM-STORE). The times: a wait of half a second against the driver's own five.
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

#include <functional>
#include <memory>
#include <optional>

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

QStringList sqlOn(const QString &path, const QString &text)
{
    QStringList out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"look"));
        db.setDatabaseName(path);
        QSqlQuery q(db);
        if (!db.open() || !q.exec(text))
            out.append(s(u"ERROR ") + q.lastError().text());
        while (q.isActive() && q.next())
            out.append(q.value(0).toString());
        q.clear();
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"look"));
    return out;
}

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

class RemoteHeldTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aFileThatIsUpToDateOpensBesideAWriter()
    {
        // Nothing has to be written, so nothing is waited for: the songs are there at once.
        Rig r;
        QVERIFY(r.start());
        const Holder held(r.path, s(u"IMMEDIATE"));
        QVERIFY(held.ok);
        Catalogue catalogue;
        QString error;
        QElapsedTimer t;
        t.start();
        QVERIFY2(catalogue.open(r.path, s(u"n1"), &error), qPrintable(error));
        QVERIFY2(t.elapsed() < 400, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(catalogue.songCount(), 5);
        QCOMPARE(catalogue.tracks().size(), 5);
        QVERIFY(!catalogue.canWrite());
    }

    void aFileHeldWholeIsSaidSoAndSoon()
    {
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        {
            const Holder held(r.path, s(u"EXCLUSIVE"));
            QVERIFY(held.ok);
            QString error;
            QElapsedTimer t;
            t.start();
            QVERIFY(!catalogue.open(r.path, s(u"n1"), &error));
            QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
            QCOMPARE(error, s(u"The catalogue is in use by another program, and is tried again."));
            QCOMPARE(error, Catalogue::heldWords());
            QCOMPARE(catalogue.songCount(), 0);
            QVERIFY(!catalogue.canWrite());
        }
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr)); // the same one, when it is free
        QCOMPARE(catalogue.songCount(), 5);
        QVERIFY(catalogue.canWrite());
    }

    void anOlderFileIsNotOpenedHalfWay_data()
    {
        QTest::addColumn<QStringList>("older");
        QTest::newRow("version 1, no column of songs") << QStringList { s(u"ALTER TABLE songs DROP COLUMN mbid"), s(u"PRAGMA user_version = 1") };
        QTest::newRow("version 1, with all its columns") << QStringList { s(u"PRAGMA user_version = 1") };
        QTest::newRow("version 2, no column of songs") << QStringList { s(u"ALTER TABLE songs DROP COLUMN mbid") };
        QTest::newRow("a queue without the column") << QStringList { s(u"CREATE TABLE pending (seq INTEGER PRIMARY KEY, songId TEXT)") };
        QTest::newRow("a table is not there") << QStringList { s(u"DROP TABLE playlist_songs") };
    }
    void anOlderFileIsNotOpenedHalfWay()
    {
        // It has to be brought up, and cannot be now: not opened, and as it was. Free, it is brought up.
        QFETCH(QStringList, older);
        Rig r;
        QVERIFY(r.start());
        for (const QString &sql : older)
            QCOMPARE(sqlOn(r.path, sql), QStringList());
        const QString shape = s(u"SELECT group_concat(sql, ';') FROM sqlite_master");
        const QStringList was = sqlOn(r.path, shape);
        Catalogue catalogue;
        QString error;
        {
            const Holder held(r.path, s(u"IMMEDIATE"));
            QVERIFY(held.ok);
            QVERIFY(!catalogue.open(r.path, s(u"n1"), &error));
            QCOMPARE(error, Catalogue::heldWords());
        }
        QCOMPARE(sqlOn(r.path, shape), was);
        QVERIFY2(catalogue.open(r.path, s(u"n1"), &error), qPrintable(error));
        QCOMPARE(sqlOn(r.path, s(u"PRAGMA user_version")), QStringList { s(u"2") });
        QCOMPARE(sqlOn(r.path, s(u"SELECT count(*) FROM pragma_table_info('songs') WHERE name = 'mbid'")), QStringList { s(u"1") });
        QCOMPARE(catalogue.songCount(), 5);
        QVERIFY(catalogue.playlists().isEmpty());
        const auto report = r.sync(&catalogue);
        QVERIFY(report && report->completed);
    }

    void aFileThatWasThereIsNotMadeAnew_data()
    {
        QTest::addColumn<bool>("opened"); // the first time; else it was held
        QTest::newRow("it was held at the first try") << false;
        QTest::newRow("it was opened before") << true;
    }
    void aFileThatWasThereIsNotMadeAnew()
    {
        // The drive with the file goes after the first look. A new file at its place would be under the mount point, and what is written
        // into it hidden when the drive is back. Asked again: none is made, and it says so; back, it is the one it was.
        QFETCH(bool, opened);
        Rig r;
        QVERIFY(r.start());
        const QString drive = r.dir.filePath(s(u"drive")), aside = r.dir.filePath(s(u"aside"));
        QVERIFY(QDir().mkpath(drive));
        const QString path = drive + s(u"/remote.db");
        QVERIFY(QFile::rename(r.path, path));
        Catalogue catalogue;
        QString error;
        {
            std::unique_ptr<Holder> held;
            if (!opened)
                held = std::make_unique<Holder>(path, s(u"EXCLUSIVE"));
            QCOMPARE(catalogue.open(path, s(u"n1"), &error), opened);
        }
        QVERIFY(QDir().rename(drive, aside));
        for (int i = 0; i < 2; ++i) {
            QVERIFY(!catalogue.open(path, s(u"n1"), &error));
            QCOMPARE(error, s(u"The catalogue is not there just now, and is tried again."));
            QVERIFY(!QFileInfo::exists(drive));
            QCOMPARE(catalogue.songCount(), 0);
            QVERIFY(!catalogue.canWrite());
        }
        QVERIFY(QDir().rename(aside, drive));
        QVERIFY2(catalogue.open(path, s(u"n1"), &error), qPrintable(error));
        QCOMPARE(catalogue.songCount(), 5);
    }

    void anotherPathIsAnotherFile()
    {
        // What was seen is that one path. For another, where no file ever was, one is made as always; and by another Catalogue.
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        const QString other = r.dir.filePath(s(u"n2/remote.db"));
        QVERIFY(catalogue.open(other, s(u"n2"), nullptr));
        QVERIFY(QFileInfo::exists(other));
        QVERIFY(QFile::remove(r.path));
        Catalogue next; // it has not seen the first one
        QVERIFY(next.open(r.path, s(u"n1"), nullptr));
        QCOMPARE(next.songCount(), 0);
    }

    void aFileThatCannotBeReadIsNotEmpty()
    {
        // Its bytes are no database any more, under an open connection, as when a drive goes bad or is pulled out. No read says "none"
        // without saying why, and it is opened again when the file is good.
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        QCOMPARE(catalogue.songCount(), 5);
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::None);
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        const QByteArray good = f.readAll();
        QVERIFY(f.seek(0) && f.write(QByteArray(good.size(), 'x')) == good.size() && f.flush());
        QVERIFY(catalogue.tracks().isEmpty());
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Lost);
        QCOMPARE(Catalogue::lostWords(), s(u"The catalogue cannot be used just now, and is tried again."));
        QVERIFY(!catalogue.canWrite());
        catalogue.playlists();
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Lost); // until it is opened again
        QVERIFY(!catalogue.open(r.path, s(u"n1"), nullptr));
        QVERIFY(f.seek(0) && f.write(good) == good.size() && f.flush());
        QCOMPARE(catalogue.songCount(), 0); // closed
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::None);
        QCOMPARE(catalogue.tracks().size(), 5);
    }

    void aDamagedFileIsSaidSoAndLeftAsItIs_data()
    {
        QTest::addColumn<int>("from"); // the bytes that are spoilt
        QTest::newRow("no database at all") << 0;
        QTest::newRow("its head is good, the list of tables is not") << 100;
    }
    void aDamagedFileIsSaidSoAndLeftAsItIs()
    {
        // Plays may be waiting in it: nothing is made in its place and nothing written into it, however often it is asked for.
        QFETCH(int, from);
        Rig r;
        QVERIFY(r.start());
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.seek(from) && f.write(QByteArray(int(f.size()) - from, 'x')) > 0 && f.flush());
        QVERIFY(f.seek(0));
        const QByteArray was = f.readAll();
        const QStringList beside = QDir(r.dir.path()).entryList(QDir::Files);
        Catalogue catalogue;
        for (int i = 0; i < 3; ++i) {
            QString error;
            QVERIFY(!catalogue.open(r.path, s(u"n1"), &error));
            QCOMPARE(error, Catalogue::damagedWords(r.path));
        }
        QCOMPARE(Catalogue::damagedWords(s(u"/a/b")), s(u"The catalogue is damaged. Plays may be waiting in it, so linuxBee makes no new one: /a/b"));
        QVERIFY(f.seek(0));
        QCOMPARE(f.readAll(), was);
        QCOMPARE(QDir(r.dir.path()).entryList(QDir::Files), beside);
    }

    void aFileThatIsHeldIsNotEmptyEither()
    {
        Rig r;
        QVERIFY(r.start());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        {
            const Holder held(r.path, s(u"EXCLUSIVE"));
            QVERIFY(held.ok);
            QVERIFY(catalogue.tracks().isEmpty());
            QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Held);
        }
        QCOMPARE(catalogue.tracks().size(), 5); // the same connection
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::None);
    }

    void aStoreWithItsFileGoneIsToldApart()
    {
        // The folder goes as the sync begins. Nothing is stored and nothing made at its place; opened again when it is back.
        Rig r;
        QVERIFY(r.start());
        const QString drive = r.dir.filePath(s(u"drive")), aside = r.dir.filePath(s(u"aside"));
        QVERIFY(QDir().mkpath(drive));
        const QString path = drive + s(u"/remote.db");
        QVERIFY(QFile::rename(r.path, path));
        r.fake.fill(7);
        Catalogue catalogue;
        QVERIFY(catalogue.open(path, s(u"n1"), nullptr));
        bool gone = false;
        const auto report = r.sync(&catalogue, [&] { gone = QDir().rename(drive, aside); });
        QVERIFY(gone);
        QVERIFY(report && !report->completed);
        QVERIFY(!report->notStored); // no other program has it
        QVERIFY(!report->refused.isEmpty() && report->refused != Catalogue::heldWords());
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::Lost);
        QVERIFY(!QFileInfo::exists(drive));
        QVERIFY(QDir().rename(aside, drive));
        QVERIFY(catalogue.open(path, s(u"n1"), nullptr));
        const auto again = r.sync(&catalogue);
        QVERIFY(again && again->completed);
        QCOMPARE(catalogue.songCount(), 7);
    }

    void aStoreThatFailsOtherwiseLosesNoFile()
    {
        // The file refuses one row and is good: it stays open, with what it had.
        Rig r;
        QVERIFY(r.start());
        QCOMPARE(sqlOn(r.path, s(u"CREATE TRIGGER no_song BEFORE INSERT ON songs BEGIN SELECT RAISE(ABORT, 'no'); END")), QStringList());
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        const auto report = r.sync(&catalogue);
        QVERIFY(report && !report->completed && !report->notStored);
        QCOMPARE(catalogue.trouble(), Catalogue::Trouble::None);
        QCOMPARE(catalogue.songCount(), 5);
    }

    void aSyncThatCannotBeStoredSaysSo()
    {
        // Held once the sync has begun: everything is read, nothing is stored, and that is told apart from other failures.
        Rig r;
        QVERIFY(r.start());
        r.fake.fill(7);
        Catalogue catalogue;
        QVERIFY(catalogue.open(r.path, s(u"n1"), nullptr));
        std::unique_ptr<Holder> held;
        qint64 longest = 0;
        QElapsedTimer pass;
        QTimer beat; // how long the thread stood still
        QObject::connect(&beat, &QTimer::timeout, &beat, [&] {
            longest = std::max(longest, pass.elapsed());
            pass.restart();
        });
        pass.start();
        beat.start(5);
        const auto report = r.sync(&catalogue, [&] { held = std::make_unique<Holder>(r.path, s(u"IMMEDIATE")); });
        QVERIFY(held && held->ok);
        longest = std::max(longest, pass.elapsed());
        beat.stop();
        QVERIFY(report);
        QVERIFY(!report->completed);
        QVERIFY(report->notStored);
        QVERIFY(!report->noAnswer);
        QCOMPARE(report->refused, Catalogue::heldWords());
        QCOMPARE(catalogue.songCount(), 5);
        QVERIFY2(longest < 2000, qPrintable(QString::number(longest)));
        held.reset();
        const auto again = r.sync(&catalogue);
        QVERIFY(again && again->completed && !again->notStored);
        QCOMPARE(catalogue.songCount(), 7);
    }

    void anotherFailureIsNotTakenForIt()
    {
        // The file is no database: its own words, and it stays as it is.
        Rig r;
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(20000, 'x'));
        f.close();
        Catalogue catalogue;
        QString error;
        QVERIFY(!catalogue.open(r.path, s(u"n1"), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(error != Catalogue::heldWords());
        QCOMPARE(QFileInfo(r.path).size(), qint64(20000));
    }
};

QTEST_GUILESS_MAIN(RemoteHeldTest)
#include "tst_remote_held.moc"
