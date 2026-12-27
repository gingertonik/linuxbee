// LOCKED ACCEPTANCE TEST (HELD-START: the window, with a server's file held by another program). Written by the planner, not
// the builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-HELD, RM-NODES). Every request goes to the fake (RM-ONLY is 127.0.0.1).
#include <QAction>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonObject>
#include <QListWidget>
#include <QMenu>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

#include <functional>
#include <memory>

#include "support/fakesubsonic.h"
#include "actions/actionregistry.h"
#include "mainwindow/mainwindow.h"
#include "navigator/navigatorpanel.h"
#include "playlists/playliststore.h"
#include "preferences/navidromepage.h"
#include "remote/reach.h"
#include "remote/remote.h"
#include "remote/servers.h"
#include "shell/libraryshell.h"
#include "shell/remoteshell.h"
#include "tracklist/tracklistmodel.h"

#include <unistd.h>
#include "tracklist/tracklistpage.h"

using namespace linuxbee;
using namespace linuxbee::ui;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// The window's commands that change a file, its tags, or the library: off for any remote track.
const QStringList kWriteCommands {
    QStringLiteral("file.editTags"), QStringLiteral("file.delete"), QStringLiteral("file.organise"),
    QStringLiteral("tools.convert"), QStringLiteral("tools.tagging.capitalise"),
    QStringLiteral("tools.tagging.inferFromFilename"), QStringLiteral("tools.tagging.removeTags"),
    QStringLiteral("tools.tagging.renumber"), QStringLiteral("tools.tagging.searchReplace"),
    QStringLiteral("track.addToPlaylist"), QStringLiteral("track.sendToAudiobooks"),
    QStringLiteral("track.sendToInbox"), QStringLiteral("track.sendToMusic"),
};
// (N-5c) on for a remote selection, as for a local one; N-4 had them off until N-5.
const QStringList kPlayCommands { QStringLiteral("track.playNow"), QStringLiteral("track.queueNext"),
    QStringLiteral("track.queueLast") };

struct Rig {
    QTemporaryDir dir;
    QString local;
    std::unique_ptr<Library> library;
    PlaylistStore playlists;
    QSettings settings;
    remote::MemoryKeyStore keys;
    ActionRegistry actions;
    MainWindow window;
    QObject standIns; // implements, for the rig, what the window's other shells do
    std::unique_ptr<LibraryShell> shell;
    std::unique_ptr<RemoteShell> remoteShell;
    QDateTime now = QDateTime(QDate(2026, 12, 9), QTime(3, 0), QTimeZone::UTC);

    Rig()
        : library(Library::open(QStringLiteral(":memory:")))
        , playlists(made(QStringLiteral("playlists")))
        , settings(dir.path() + QStringLiteral("/s.ini"), QSettings::IniFormat)
        , window(&actions, &settings)
    {
        made(QStringLiteral("music"));
        local = dir.path() + QStringLiteral("/music/a.flac");
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), local))
            QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
        if (library->addFile(local, QStringLiteral("Music"), now) == 0)
            QTest::qFail("could not add a fixture", __FILE__, __LINE__);
    }
    QString made(const QString &name)
    {
        QDir(dir.path()).mkpath(name);
        return dir.path() + QLatin1Char('/') + name;
    }
    void addServer(const FakeSubsonic &fake, const QString &apiKey = {})
    {
        remote::ServerList list(&settings, &keys);
        const QString words = list.add(fake.url(), apiKey.isEmpty() ? fake.key : apiKey);
        if (!words.isEmpty())
            QTest::qFail(qPrintable(QStringLiteral("server not kept: ") + words), __FILE__, __LINE__);
    }
    void start(int timeoutMs = 0)
    {
        ShellHooks hooks;
        hooks.now = [this] { return now; };
        hooks.confirm = [](const QString &) { return true; };
        shell = std::make_unique<LibraryShell>(&window, &actions, library.get(), &playlists, &settings, hooks);
        for (const QString &id : kWriteCommands + kPlayCommands
                + QStringList { QStringLiteral("file.remove"), QStringLiteral("edit.find"), QStringLiteral("edit.preferences") })
            if (!actions.isImplemented(id))
                actions.implement(id, &standIns, [] { });
        remoteShell = std::make_unique<RemoteShell>(shell.get(), &settings, &keys, made(QStringLiteral("data")));
        if (timeoutMs > 0)
            remoteShell->setTimeoutMs(timeoutMs);
    }
    bool syncAndWait(int count = 1)
    {
        QSignalSpy spy(remoteShell.get(), &RemoteShell::synced);
        remoteShell->syncAll();
        for (int i = 0; i < 1500 && spy.count() < count; ++i)
            QTest::qWait(10);
        return spy.count() == count;
    }
    QAction *action(const QString &id) { return actions.action(id); }
    remote::ServerEntry::State state()
    {
        remote::ServerList list(&settings, &keys);
        return list.servers().value(0).state;
    }
    QList<qint64> shownIds()
    {
        QList<qint64> out;
        for (int row = 0; row < shell->model()->rowCount(); ++row)
            out.append(shell->model()->trackId(row));
        return out;
    }
    QStringList onAmong(const QStringList &ids)
    {
        QStringList on;
        for (const QString &id : ids)
            if (QAction *a = action(id); a && a->isEnabled())
                on.append(id);
        on.sort();
        return on;
    }
    bool refreshWait(int ms = 600)
    {
        QSignalSpy spy(remoteShell.get(), &RemoteShell::synced);
        action(QStringLiteral("view.refresh"))->trigger();
        for (int i = 0; i < ms / 10 && spy.count() < 1; ++i)
            QTest::qWait(10);
        return spy.count() == 1;
    }
    QStringList offAmong(const QStringList &ids)
    {
        QStringList off;
        for (const QString &id : ids)
            if (QAction *a = action(id); !a || !a->isEnabled())
                off.append(id);
        return off;
    }
};

}

namespace {

const QString kHeld = QStringLiteral("Navidrome (127.0.0.1): The catalogue is in use by another program, and is tried again.");

// Another program holds a server's remote.db: "IMMEDIATE", it writes, and others may read; "EXCLUSIVE", nobody else may.
struct Holder {
    QString name;
    bool ok = false;
    Holder(const QString &path, const QString &how)
        : name(s(u"holder ") + path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), name);
        db.setDatabaseName(path);
        ok = db.open() && QSqlQuery(db).exec(s(u"BEGIN ") + how);
    }
    ~Holder()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            QSqlQuery(db).exec(s(u"ROLLBACK"));
            db.close();
        }
        QSqlDatabase::removeDatabase(name);
    }
};

struct Window : Rig {
    FakeSubsonic fake;
    std::unique_ptr<QSignalSpy> synced;
    QString db(const QString &key = s(u"n1")) const { return dir.path() + s(u"/data/remote/") + key + s(u"/remote.db"); }
    // 30 songs synced; then the program is closed.
    bool before()
    {
        if (!fake.listen())
            return false;
        fake.fill(30);
        addServer(fake);
        start(3000);
        if (!syncAndWait())
            return false;
        remoteShell.reset();
        shell.reset();
        fake.requests.clear();
        return true;
    }
    void open(int retryMs)
    {
        start(3000);
        remoteShell->setHeldRetryMs(retryMs);
        synced = std::make_unique<QSignalSpy>(remoteShell.get(), &RemoteShell::synced);
        remoteShell->syncAll();
    }
    int completed() const
    {
        int n = 0;
        for (const QList<QVariant> &each : *synced)
            n += each.at(1).toBool() ? 1 : 0;
        return n;
    }
};

}

class RemoteShellHeldTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aFileHeldAtTheStartIsSyncedWhenItIsFree_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<int>("shown");
        QTest::newRow("another program writes: the songs are shown") << s(u"IMMEDIATE") << 30;
        QTest::newRow("held whole: no song yet") << s(u"EXCLUSIVE") << 0;
    }
    void aFileHeldAtTheStartIsSyncedWhenItIsFree()
    {
        // Said once; the server is asked nothing meanwhile. Free: by itself, the node fills and the sync is made, so that
        // what waits for a sync (the plays) goes.
        QFETCH(QString, how);
        QFETCH(int, shown);
        Window w;
        QVERIFY(w.before());
        w.fake.fill(31);
        {
            const Holder held(w.db(), how);
            QVERIFY(held.ok);
            w.open(150);
            QTRY_COMPARE(w.synced->size(), 1);
            QCOMPARE(w.completed(), 0);
            QCOMPARE(w.remoteShell->lastMessage(), kHeld);
            QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
            QTRY_COMPARE(w.shell->model()->rowCount(), shown);
            QTest::qWait(1500);
            QVERIFY(w.fake.requests.isEmpty());
            QCOMPARE(w.synced->size(), 1);
        }
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QCOMPARE(w.synced->size(), 2);
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 31 songs."));
        QTRY_COMPARE(w.shell->model()->rowCount(), 31);
        QTest::qWait(500);
        QCOMPARE(w.synced->size(), 2); // and not once more
    }

    void theWindowDoesNotStandStill()
    {
        // Two servers, both files held whole. The driver's own wait is 5 s at each open: ten and more.
        Window w;
        FakeSubsonic second;
        QVERIFY(second.listen());
        second.fill(3);
        w.addServer(second);
        QVERIFY(w.fake.listen());
        w.fake.fill(30);
        w.addServer(w.fake);
        w.start(3000);
        QVERIFY(w.syncAndWait(2));
        w.remoteShell.reset();
        w.shell.reset();
        const Holder one(w.db(), s(u"EXCLUSIVE")), two(w.db(s(u"n2")), s(u"EXCLUSIVE"));
        QVERIFY(one.ok && two.ok);
        QElapsedTimer t;
        t.start();
        w.open(60000);
        QVERIFY2(t.elapsed() < 4000, qPrintable(QString::number(t.elapsed())));
        QTRY_COMPARE(w.synced->size(), 2);
    }

    void aFileHeldDuringTheSyncIsSyncedAgain()
    {
        // Free as the sync begins, held as it is to be stored: said, and made again when it is free.
        Window w;
        QVERIFY(w.before());
        w.fake.fill(31);
        std::unique_ptr<Holder> held;
        w.fake.pre = [&](const FakeSubsonic::Request &) {
            if (!held)
                held = std::make_unique<Holder>(w.db(), s(u"IMMEDIATE"));
            return 0;
        };
        w.open(150);
        QTRY_COMPARE_WITH_TIMEOUT(w.synced->size(), 1, 10000);
        QVERIFY(held && held->ok);
        QCOMPARE(w.completed(), 0);
        QCOMPARE(w.remoteShell->lastMessage(), kHeld);
        const qsizetype asked = w.fake.requests.size();
        QTest::qWait(800);
        QCOMPARE(w.fake.requests.size(), asked); // the server is not read again to store nothing again
        w.fake.pre = nullptr;
        held.reset();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QCOMPARE(w.synced->size(), 2);
    }

    void aDriveThatGoesMeanwhileGetsNoNewFile()
    {
        // Held at the start; then its drive goes, before the window looks again. The looks make no file at its place, by themselves or
        // asked for by hand, and the server is asked nothing. When the drive is back it is synced.
        Window w;
        QVERIFY(w.before());
        const QString folder = QFileInfo(w.db()).path(), aside = w.dir.path() + s(u"/aside");
        auto held = std::make_unique<Holder>(w.db(), s(u"EXCLUSIVE"));
        QVERIFY(held->ok);
        w.open(150);
        QTRY_COMPARE(w.synced->size(), 1);
        held.reset();
        QVERIFY(QDir().rename(folder, aside)); // no look has come between
        QTest::qWait(800);
        QVERIFY(!QFileInfo::exists(folder));
        w.remoteShell->syncAll();
        QTRY_COMPARE(w.synced->size(), 2);
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): The catalogue is not there just now, and is tried again."));
        QTest::qWait(400);
        QVERIFY(!QFileInfo::exists(folder));
        QVERIFY(w.fake.requests.isEmpty());
        QCOMPARE(w.completed(), 0);
        QVERIFY(QDir().rename(aside, folder));
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 30 songs."));
    }

    void aFileThatCannotBeReadKeepsTheList()
    {
        // The node is on show, and the file's bytes are no database any more. The window goes on showing the 30 songs, says so, and asks the
        // server nothing. When the file is good the sync that was asked for is made by itself.
        Window w;
        QVERIFY(w.before());
        w.open(150);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 30);
        QFile f(w.db());
        QVERIFY(f.open(QIODevice::ReadWrite));
        const QByteArray good = f.readAll();
        QVERIFY(f.seek(0) && f.write(QByteArray(good.size(), 'x')) == good.size() && f.flush());
        w.fake.fill(31);
        const qsizetype asked = w.fake.requests.size();
        w.remoteShell->syncAll();
        QTRY_COMPARE(w.synced->size(), 2);
        QTest::qWait(600);
        QCOMPARE(w.completed(), 1);
        QCOMPARE(w.fake.requests.size(), asked);
        QCOMPARE(w.shell->model()->rowCount(), 30);
        QVERIFY(!w.remoteShell->lastMessage().contains(s(u"30 songs")));
        QVERIFY(f.seek(0) && f.write(good) == good.size() && f.flush());
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 2, 10000);
        QTRY_COMPARE(w.shell->model()->rowCount(), 31);
    }

    void aDamagedFileIsSaidOnceAndNotReplaced()
    {
        // No database any more at the start. It is said, once, with where it is; the server is asked nothing; the file stays as it is. A good
        // one put back is taken up by itself.
        Window w;
        QVERIFY(w.before());
        QFile f(w.db());
        QVERIFY(f.open(QIODevice::ReadWrite));
        const QByteArray good = f.readAll();
        const QByteArray bad(good.size(), 'x');
        QVERIFY(f.seek(0) && f.write(bad) == bad.size() && f.flush());
        w.open(100);
        QTRY_COMPARE(w.synced->size(), 1);
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): ") + remote::Catalogue::damagedWords(w.db()));
        QTest::qWait(300);
        QSignalSpy told(w.window.statusBar(), &QStatusBar::messageChanged);
        QTest::qWait(700);
        QCOMPARE(told.size(), 0);
        w.window.statusBar()->showMessage(s(u"another's words")); // not written over at each look
        QTest::qWait(700);
        QCOMPARE(w.window.statusBar()->currentMessage(), s(u"another's words"));
        QVERIFY(w.fake.requests.isEmpty());
        QVERIFY(f.seek(0));
        QCOMPARE(f.readAll(), bad);
        QVERIFY(f.seek(0) && f.write(good) == good.size() && f.flush());
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
    }

    void aFileThatOpensAndCannotBeReadIsNotLookedAtForEver()
    {
        // One page is spoilt, the first of the songs' own: the file opens, its songs can be counted, and not read or stored. The server is read
        // twice at most, it is said that the file is damaged, and then nothing is asked, read or said any more. The file stays as it is.
        Window w;
        QVERIFY(w.before());
        qint64 page = 0, size = 0;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"page"));
            db.setDatabaseName(w.db());
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(s(u"SELECT rootpage FROM sqlite_master WHERE name = 'songs'")) && q.next());
            page = q.value(0).toLongLong();
            QVERIFY(q.exec(s(u"PRAGMA page_size")) && q.next());
            size = q.value(0).toLongLong();
            q.clear();
            db.close();
        }
        QSqlDatabase::removeDatabase(s(u"page"));
        QFile f(w.db());
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(page > 1 && f.seek((page - 1) * size) && f.write(QByteArray(int(size), 'x')) == size && f.flush());
        QVERIFY(f.seek(0));
        const QByteArray bad = f.readAll();
        w.open(100);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        const QString words = s(u"Navidrome (127.0.0.1): ") + remote::Catalogue::damagedWords(w.db());
        QTRY_COMPARE_WITH_TIMEOUT(w.remoteShell->lastMessage(), words, 15000);
        QTest::qWait(500);
        QCOMPARE(w.completed(), 0);
        QVERIFY2(w.synced->size() <= 2, qPrintable(QString::number(w.synced->size())));
        const qsizetype asked = w.fake.requests.size();
        const int reads = w.remoteShell->catalogueReads();
        QSignalSpy told(w.window.statusBar(), &QStatusBar::messageChanged);
        QTest::qWait(1200);
        QCOMPARE(w.fake.requests.size(), asked);
        QCOMPARE(w.remoteShell->catalogueReads(), reads);
        QCOMPARE(told.size(), 0);
        QVERIFY(f.seek(0));
        QCOMPARE(f.readAll(), bad);
    }

    void aFileHeldWholeAsItIsStoredKeepsTheList()
    {
        // Another program takes the file for itself during the sync: the node is read again after it, and cannot be. It is not empty.
        Window w;
        QVERIFY(w.before());
        w.open(150);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 30);
        w.fake.fill(31);
        std::unique_ptr<Holder> held;
        w.fake.pre = [&](const FakeSubsonic::Request &) {
            if (!held)
                held = std::make_unique<Holder>(w.db(), s(u"EXCLUSIVE"));
            return 0;
        };
        w.remoteShell->syncAll();
        QTRY_COMPARE_WITH_TIMEOUT(w.synced->size(), 2, 10000);
        QVERIFY(held && held->ok);
        QTest::qWait(300);
        QCOMPARE(w.shell->model()->rowCount(), 30);
        w.fake.pre = nullptr;
        held.reset();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 2, 10000);
        QTRY_COMPARE(w.shell->model()->rowCount(), 31);
    }

    void aDriveThatComesBackOverANewFileIsTakenUp()
    {
        // Started with the drive away: a new file is made and synced. The drive comes back over it: the next sync cannot be stored, and is made
        // again by itself, into the drive's file. Before, every one failed until a restart.
        Window w;
        QVERIFY(w.before());
        const QString folder = QFileInfo(w.db()).path(), aside = w.dir.path() + s(u"/aside");
        QVERIFY(QDir().rename(folder, aside));
        w.open(150);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QVERIFY(QDir().rename(folder, w.dir.path() + s(u"/under")));
        QVERIFY(QDir().rename(aside, folder));
        w.fake.fill(31);
        w.remoteShell->syncAll();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 2, 10000);
        QCOMPARE(w.synced->size(), 3); // one that failed
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 31);
    }

    void aFileThatIsNeverStoredIsNotSyncedForEver()
    {
        // No journal can be made in the folder, so every store fails, though the file opens well each time. The server is read twice for it,
        // not every 30 s; its songs stay on show; and a refresh by hand tries again.
        if (::geteuid() == 0)
            QSKIP("the superuser can write everywhere");
        Window w;
        QVERIFY(w.before());
        w.open(150);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 30);
        const QString folder = QFileInfo(w.db()).path();
        const QFile::Permissions was = QFile::permissions(folder);
        QVERIFY(QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner));
        w.fake.fill(31);
        w.remoteShell->syncAll();
        const bool twice = QTest::qWaitFor([&w] { return w.synced->size() >= 3; }, 10000);
        QTest::qWait(1500);
        const qsizetype synced = w.synced->size();
        const int rows = w.shell->model()->rowCount();
        QVERIFY(QFile::setPermissions(folder, was));
        QVERIFY(twice);
        QCOMPARE(synced, 3);
        QCOMPARE(rows, 30);
        QCOMPARE(w.completed(), 1);
        w.remoteShell->syncAll();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 2, 10000);
        QTRY_COMPARE(w.shell->model()->rowCount(), 31);
    }

    void aRefreshByHandLooksAtOnce()
    {
        Window w;
        QVERIFY(w.before());
        {
            const Holder held(w.db(), s(u"EXCLUSIVE"));
            QVERIFY(held.ok);
            w.open(60000);
            QTRY_COMPARE(w.synced->size(), 1);
            w.remoteShell->syncAll();
            QTRY_COMPARE(w.synced->size(), 2);
            QCOMPARE(w.completed(), 0);
        }
        w.remoteShell->syncAll();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QCOMPARE(w.synced->size(), 3);
    }

    void aServerTakenOutMeanwhileIsLookedAtNoMore()
    {
        Window w;
        QVERIFY(w.before());
        {
            const Holder held(w.db(), s(u"EXCLUSIVE"));
            QVERIFY(held.ok);
            w.open(150);
            QTRY_COMPARE(w.synced->size(), 1);
            remote::ServerList list(&w.settings, &w.keys);
            QCOMPARE(list.remove(s(u"n1")), QString());
        }
        QTest::qWait(1000);
        QVERIFY(w.fake.requests.isEmpty());
        QCOMPARE(w.completed(), 0);
    }

    void aRefusedServerIsAskedNothing()
    {
        // RM-STATE: its key was refused; the file is free again, and still nothing is asked.
        Window w;
        QVERIFY(w.before());
        {
            const Holder held(w.db(), s(u"EXCLUSIVE"));
            QVERIFY(held.ok);
            w.open(150);
            QTRY_COMPARE(w.synced->size(), 1);
            remote::ServerList list(&w.settings, &w.keys);
            QCOMPARE(list.setState(s(u"n1"), remote::ServerEntry::State::Refused), QString());
        }
        QTest::qWait(1000);
        QVERIFY(w.fake.requests.isEmpty());
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 30); // its songs are shown all the same
    }
};

QTEST_MAIN(RemoteShellHeldTest)
#include "tst_ui_remote_held.moc"
