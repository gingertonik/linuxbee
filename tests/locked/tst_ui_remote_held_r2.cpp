// LOCKED ACCEPTANCE TEST (HELD-START round 2: the reason for an empty node, the waits, and what stays on show). The rows on the
// commit, the waits and the empty node are the reviewer's proposal, the rest the planner's; not the builder's. The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-HELD). Every request goes to the fake.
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
#include <QTimer>
#include <QTreeView>
#include <QTimeZone>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

#include <functional>
#include <algorithm>
#include <memory>
#include <vector>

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

namespace {

// Every text of the navigator's tree, a row's columns joined.
void rowsOf(const QAbstractItemModel *model, const QModelIndex &parent, QStringList *out)
{
    for (int row = 0; row < model->rowCount(parent); ++row) {
        QStringList texts;
        for (int column = 0; column < model->columnCount(parent); ++column)
            texts.append(model->index(row, column, parent).data().toString());
        out->append(texts.join(u'|'));
        rowsOf(model, model->index(row, 0, parent), out);
    }
}

QStringList treeOf(const LibraryShell &shell)
{
    QStringList out;
    if (const auto *tree = shell.navigator()->findChild<QTreeView *>())
        rowsOf(tree->model(), {}, &out);
    return out;
}

// The file's bytes with the first page of its songs spoilt: it opens, and its songs cannot be read.
QByteArray withABadPage(const QString &path)
{
    qint64 page = 0, size = 0;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(s(u"QSQLITE"), s(u"page"));
        db.setDatabaseName(path);
        QSqlQuery q(db);
        if (db.open() && q.exec(s(u"SELECT rootpage FROM sqlite_master WHERE name = 'songs'")) && q.next())
            page = q.value(0).toLongLong();
        if (q.exec(s(u"PRAGMA page_size")) && q.next())
            size = q.value(0).toLongLong();
        q.clear();
        db.close();
    }
    QSqlDatabase::removeDatabase(s(u"page"));
    QFile f(path);
    if (page < 2 || size < 512 || !f.open(QIODevice::ReadOnly))
        return {};
    QByteArray bytes = f.readAll();
    return bytes.replace((page - 1) * size, size, QByteArray(int(size), 'x'));
}

}

class RemoteShellHeldR2Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }

    void aNodeWithNothingToShowSaysWhy_data()
    {
        QTest::addColumn<QString>("what");
        QTest::newRow("held whole") << s(u"held");
        QTest::newRow("its folder gone") << s(u"gone");
        QTest::newRow("damaged") << s(u"damaged");
    }
    void aNodeWithNothingToShowSaysWhy()
    {
        // RM-HELD: another node of that server opened meanwhile has nothing to show; the status bar says why. The words were said before, and
        // another server's line has been in the bar since. Each node opened says it; a library change with the node on show does not.
        QFETCH(QString, what);
        Window w;
        FakeSubsonic second;
        QVERIFY(second.listen());
        second.fill(3);
        w.fake.fill(30);
        QVERIFY(w.fake.listen());
        FakeSubsonic::Playlist mix;
        mix.id = s(u"p1");
        mix.name = s(u"Mix");
        mix.songIds = QStringList { s(u"s1"), s(u"s2") };
        w.fake.playlists.append(mix);
        w.addServer(w.fake);
        w.addServer(second);
        w.start(3000);
        w.remoteShell->setHeldRetryMs(60000);
        QVERIFY(w.syncAndWait(2));
        std::unique_ptr<Holder> held;
        const QString folder = QFileInfo(w.db()).path(), aside = w.dir.path() + s(u"/aside");
        if (what == s(u"held")) {
            held = std::make_unique<Holder>(w.db(), s(u"EXCLUSIVE"));
            QVERIFY(held->ok);
        } else if (what == s(u"gone")) {
            QVERIFY(QDir().rename(folder, aside));
        } else {
            QFile f(w.db());
            QVERIFY(f.open(QIODevice::ReadWrite));
            const qint64 size = f.size();
            QVERIFY(f.write(QByteArray(int(size), 'x')) == size && f.flush());
        }
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QVERIFY(w.refreshWait(3000));
        const QString why = w.remoteShell->lastMessage();
        QVERIFY(why.contains(s(u"The catalogue")));
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n2")));
        QVERIFY(w.refreshWait(3000));
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 3 songs."));
        for (const QString &node : { s(u"remote:n1"), s(u"remote:n1/playlist:p1") }) {
            w.window.statusBar()->showMessage(s(u"another line"));
            QVERIFY(w.shell->navigator()->selectNode(node));
            QCOMPARE(w.shell->model()->rowCount(), 0);
            QVERIFY2(w.window.statusBar()->currentMessage().contains(s(u"The catalogue")), qPrintable(w.window.statusBar()->currentMessage()));
        }
        w.window.statusBar()->showMessage(s(u"another line"));
        w.library->recordPlay(w.library->tracks().value(0).id, w.now);
        QCOMPARE(w.window.statusBar()->currentMessage(), s(u"another line"));
    }

    void aSyncHeldAtItsStoreWaitsTwiceAsLongEachTime()
    {
        // Another program takes the file at every sync's end and lets it go: each time the server was read whole for nothing. The waits are 1, 2, 4
        // and 8 times the time between two looks; a refresh by hand makes it at once and begins again at 1; so does a sync that was stored.
        Window w;
        QVERIFY(w.before());
        std::unique_ptr<Holder> held;
        QList<qint64> began;
        QElapsedTimer t;
        t.start();
        int status = 0;
        bool take = true;
        w.fake.pre = [&](const FakeSubsonic::Request &r) {
            if (r.endpoint != s(u"getScanStatus"))
                return 0;
            if (++status % 2 == 1) {
                began.append(t.elapsed());
            } else if (take) {
                held = std::make_unique<Holder>(w.db(), s(u"EXCLUSIVE"));
                QTimer::singleShot(700, &w.window, [&] { held.reset(); }); // past the store's half second
            }
            return 0;
        };
        w.open(1000);
        QTest::qWait(13000);
        const qsizetype alone = began.size();
        QVERIFY2(alone >= 3 && alone <= 5, qPrintable(QString::number(alone))); // 0, 1.., 3.., 7.. s; each with its own half second
        for (qsizetype i = 2; i < alone; ++i)
            QVERIFY(began.at(i) - began.at(i - 1) > (began.at(i - 1) - began.at(i - 2)) * 3 / 2);
        QTRY_VERIFY(!held);
        w.remoteShell->syncAll(); // by hand: now
        QTRY_COMPARE_WITH_TIMEOUT(began.size(), alone + 1, 800);
        QTRY_COMPARE_WITH_TIMEOUT(began.size(), alone + 2, 4500); // and from 1 again
        take = false;
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 9000);
    }

    void aReaderAtTheSyncsEndIsWaitedFor()
    {
        // Another program only reads as the sync is stored. It is said, and the sync is made again by itself when the reader has gone.
        Window w;
        QVERIFY(w.before());
        std::unique_ptr<Holder> reader;
        int status = 0;
        w.fake.pre = [&](const FakeSubsonic::Request &r) {
            if (r.endpoint == s(u"getScanStatus") && ++status == 2) {
                reader = std::make_unique<Holder>(w.db(), s(u"DEFERRED"));
                QSqlQuery read(QSqlDatabase::database(reader->name, false));
                reader->ok = read.exec(s(u"SELECT count(*) FROM songs")) && read.next();
                QTimer::singleShot(1200, &w.window, [&] { reader.reset(); });
            }
            return 0;
        };
        w.fake.fill(31);
        w.open(200);
        QTRY_COMPARE(w.synced->size(), 1);
        QCOMPARE(w.completed(), 0);
        QCOMPARE(w.remoteShell->lastMessage(), kHeld);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QCOMPARE(w.remoteShell->lastMessage(), s(u"Navidrome (127.0.0.1): 31 songs."));
    }

    void severalBadFilesAreLookedAtOneByOne()
    {
        // Four servers, each file held whole. Every one is looked at, and synced when it is free; and the window stands for one file at a
        // time, a tenth of a second, not for all in one go.
        constexpr int kServers = 4;
        Window w;
        std::vector<std::unique_ptr<FakeSubsonic>> fakes;
        for (int i = 0; i < kServers; ++i) {
            fakes.push_back(std::make_unique<FakeSubsonic>());
            QVERIFY(fakes.back()->listen());
            fakes.back()->fill(3 + i);
            w.addServer(*fakes.back());
        }
        w.start(3000);
        QVERIFY(w.syncAndWait(kServers));
        w.remoteShell.reset();
        w.shell.reset();
        std::vector<std::unique_ptr<Holder>> held;
        for (int i = 1; i <= kServers; ++i) {
            held.push_back(std::make_unique<Holder>(w.db(s(u"n%1").arg(i)), s(u"EXCLUSIVE")));
            QVERIFY(held.back()->ok);
        }
        w.open(700);
        QTRY_COMPARE(w.synced->size(), kServers);
        QCOMPARE(w.completed(), 0);
        qint64 longest = 0;
        QElapsedTimer pass;
        QTimer beat;
        connect(&beat, &QTimer::timeout, &beat, [&] { longest = std::max(longest, pass.restart()); });
        pass.start();
        beat.start(5);
        QTest::qWait(3000);
        beat.stop();
        QVERIFY2(longest >= 60, qPrintable(QString::number(longest))); // they were looked at
        QVERIFY2(longest < 300, qPrintable(QString::number(longest)));
        held.clear();
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), kServers, 15000);
        for (int i = 1; i <= kServers; ++i) {
            QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n%1").arg(i)));
            QTRY_COMPARE(w.shell->model()->rowCount(), 2 + i);
        }
    }

    void theNavigatorKeepsItsCountAndItsPlaylists()
    {
        // One server's folder is gone, and another's sync writes the navigator anew: the first keeps its 30 and its playlist.
        Window w;
        FakeSubsonic second;
        QVERIFY(second.listen());
        second.fill(3);
        w.fake.fill(30);
        QVERIFY(w.fake.listen());
        FakeSubsonic::Playlist mix;
        mix.id = s(u"p1");
        mix.name = s(u"Mix");
        mix.songIds = QStringList { s(u"s1"), s(u"s2") };
        w.fake.playlists.append(mix);
        w.addServer(w.fake);
        w.addServer(second);
        w.start(3000);
        w.remoteShell->setHeldRetryMs(60000);
        QVERIFY(w.syncAndWait(2));
        const auto kept = [&w] {
            const QStringList rows = treeOf(*w.shell);
            return w.shell->navigator()->nodes().contains(s(u"remote:n1/playlist:p1"))
                && std::any_of(rows.cbegin(), rows.cend(), [](const QString &row) { return row.startsWith(s(u"Navidrome (127.0.0.1)")) && row.contains(s(u"30")); });
        };
        QVERIFY2(kept(), qPrintable(treeOf(*w.shell).join(u' ')));
        QVERIFY(QDir().rename(QFileInfo(w.db()).path(), w.dir.path() + s(u"/aside")));
        second.fill(4);
        QVERIFY(w.syncAndWait(2));
        QTRY_VERIFY(treeOf(*w.shell).join(u' ').contains(s(u"4")));
        QVERIFY2(kept(), qPrintable(treeOf(*w.shell).join(u' ')));
    }

    void playingTracksKeepsItsNames()
    {
        // The songs that play are listed by their names while their server's file cannot be read.
        Window w;
        QVERIFY(w.before());
        w.open(60000);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        w.shell->setPlayingPaths({ remote::songUri(s(u"n1"), s(u"s3")), remote::songUri(s(u"n1"), s(u"s5")) });
        QVERIFY(w.shell->navigator()->selectNode(s(u"playing")));
        QTRY_COMPARE(w.shell->nodeTracks().size(), 2);
        const Holder held(w.db(), s(u"EXCLUSIVE"));
        QVERIFY(held.ok);
        QTest::qWait(50); // what was read for the node is let go
        w.shell->reloadNode();
        QCOMPARE(w.shell->nodeTracks().size(), 2);
        QCOMPARE(w.shell->nodeTracks().at(1).tags.fields.value(s(u"Title")), QStringList { s(u"Song 5") });
        QCOMPARE(w.remoteShell->lastMessage(), kHeld);
    }

    void theLookFillsTheNode()
    {
        // The node is on show, empty, for a file held since the start. The server refused its key, so no sync comes: the songs are shown by the
        // look alone, when the file is free.
        Window w;
        QVERIFY(w.before());
        remote::ServerList list(&w.settings, &w.keys);
        QCOMPARE(list.setState(s(u"n1"), remote::ServerEntry::State::Refused), QString());
        auto held = std::make_unique<Holder>(w.db(), s(u"EXCLUSIVE"));
        QVERIFY(held->ok);
        w.open(200);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTest::qWait(500);
        QCOMPARE(w.shell->model()->rowCount(), 0);
        held.reset();
        QTRY_COMPARE(w.shell->model()->rowCount(), 30);
        QVERIFY(w.fake.requests.isEmpty());
    }

    void aListOnShowOutlivesAFileThatOpensAndCannotBeRead()
    {
        // The file goes bad under the window, and what comes back in its place opens and cannot be read. The 30 songs stay on show.
        Window w;
        QVERIFY(w.before());
        const QByteArray bad = withABadPage(w.db());
        QVERIFY(!bad.isEmpty());
        w.open(200);
        QTRY_COMPARE_WITH_TIMEOUT(w.completed(), 1, 10000);
        QVERIFY(w.shell->navigator()->selectNode(s(u"remote:n1")));
        QTRY_COMPARE(w.shell->model()->rowCount(), 30);
        QFile f(w.db());
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.write(QByteArray(int(f.size()), 'x')) > 0 && f.flush());
        w.remoteShell->syncAll();
        QTRY_COMPARE(w.synced->size(), 2);
        QCOMPARE(w.shell->model()->rowCount(), 30);
        const int reads = w.remoteShell->catalogueReads();
        QVERIFY(f.resize(0) && f.seek(0) && f.write(bad) == bad.size() && f.flush());
        QTest::qWait(1500);
        QCOMPARE(w.completed(), 1);
        QCOMPARE(w.shell->model()->rowCount(), 30);
        w.library->recordPlay(w.library->tracks().value(0).id, w.now); // the node is read again
        QTest::qWait(100);
        QCOMPARE(w.shell->model()->rowCount(), 30);
        QVERIFY(w.remoteShell->catalogueReads() <= reads + 2);
    }
};

QTEST_MAIN(RemoteShellHeldR2Test)
#include "tst_ui_remote_held_r2.moc"
