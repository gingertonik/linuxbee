// LOCKED ACCEPTANCE TEST (the playlist store removes the half-made spares linuxBee left; a spare is
// held while it is written; fix-h2a2c). Written by the reviewer, not the builder. The builder makes
// these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/playlists.md (Y-SAME, Y-LEFTOVERS) and tag-safe-save.md
// (NM-SCRATCH-HOLD). The spare of Y-SAME is `.lbsave-` and six of a to z and 0 to 9, beside the
// playlist file. `removeLeftovers()` sweeps the store's folder and the folders in it, links not
// followed. LINUXBEE_LEFTOVER_AGE is 0 except where a row says. Every file is made here.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "playlists/playliststore.h"

using namespace linuxbee;

namespace {

bool put(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool there(const QString &path)
{
    struct stat info { };
    return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
}

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArrayLiteral("<cannot open>");
}

// The test's own hold on a file, as another program's (the real call, not the seam).
struct Held {
    int fd = -1;
    explicit Held(const QString &path)
    {
        fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            fd = -1;
        }
    }
    ~Held()
    {
        if (fd >= 0)
            ::close(fd);
    }
    Held(const Held &) = delete;
    Held &operator=(const Held &) = delete;
};

}

class PlaylistLeftoversTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void theyAreRemovedAndNamed();
    void aSpareSomebodyHoldsStays();
    void aYoungSpareStays();
    void onlyTheExactShapeIsRemoved();
    void aFolderReachedByALinkIsNotGoneInto();
    void aSpareIsHeldWhileItIsWritten();

private:
    QTemporaryDir *m_dir = nullptr;
    QString m_root;
};

void PlaylistLeftoversTest::init()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "0");
    m_dir = new QTemporaryDir;
    QVERIFY(m_dir->isValid());
    m_root = QFileInfo(m_dir->path()).canonicalFilePath() + QStringLiteral("/playlists");
    QVERIFY(QDir().mkpath(m_root));
}

void PlaylistLeftoversTest::cleanup()
{
    delete m_dir;
    m_dir = nullptr;
    qunsetenv("LINUXBEE_LEFTOVER_AGE");
}

void PlaylistLeftoversTest::theyAreRemovedAndNamed()
{
    QVERIFY(put(m_root + QStringLiteral("/List.m3u8"), "/music/a.flac\n"));
    QVERIFY(put(m_root + QStringLiteral("/.lbsave-ab12cd"), "half"));
    QVERIFY(put(m_root + QStringLiteral("/Rock/.lbsave-zz99zz"), "half"));
    PlaylistStore store(m_root);
    QCOMPARE(store.removeLeftovers(),
        QStringList({ m_root + QStringLiteral("/.lbsave-ab12cd"),
            m_root + QStringLiteral("/Rock/.lbsave-zz99zz") }));
    QVERIFY(!there(m_root + QStringLiteral("/.lbsave-ab12cd")));
    QVERIFY(!there(m_root + QStringLiteral("/Rock/.lbsave-zz99zz")));
    QCOMPARE(bytesOf(m_root + QStringLiteral("/List.m3u8")), QByteArray("/music/a.flac\n"));
}

void PlaylistLeftoversTest::aSpareSomebodyHoldsStays()
{
    const QString spare = m_root + QStringLiteral("/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    const Held hold(spare);
    QVERIFY(hold.fd >= 0);
    PlaylistStore store(m_root);
    QCOMPARE(store.removeLeftovers(), QStringList());
    QVERIFY(there(spare));
}

void PlaylistLeftoversTest::aYoungSpareStays()
{
    qputenv("LINUXBEE_LEFTOVER_AGE", "600");
    const QString spare = m_root + QStringLiteral("/.lbsave-ab12cd");
    QVERIFY(put(spare, "half"));
    PlaylistStore store(m_root);
    QCOMPARE(store.removeLeftovers(), QStringList());
    QVERIFY(there(spare));
}

void PlaylistLeftoversTest::onlyTheExactShapeIsRemoved()
{
    // The tag save's `.lbsave-XXXXXX-NAME` is not the store's, nor are capitals.
    const QStringList kept = { QStringLiteral(".lbsave-ab12c"), QStringLiteral(".lbsave-ab12cde"),
        QStringLiteral(".lbsave-AB12CD"), QStringLiteral(".lbsave-ab12cd-x.flac"),
        QStringLiteral(".lbsave-ab_2cd"), QStringLiteral("x.lbsave-ab12cd") };
    for (const QString &name : kept)
        QVERIFY(put(m_root + QLatin1Char('/') + name, "keep"));
    const QString outside = m_dir->path() + QStringLiteral("/outside");
    QVERIFY(put(outside, "not ours"));
    QVERIFY(::symlink(QFile::encodeName(outside).constData(),
                QFile::encodeName(m_root + QStringLiteral("/.lbsave-l1nk00")).constData())
        == 0);
    QVERIFY(QDir().mkpath(m_root + QStringLiteral("/.lbsave-f0ld3r")));
    PlaylistStore store(m_root);
    QCOMPARE(store.removeLeftovers(), QStringList());
    for (const QString &name : kept)
        QVERIFY2(there(m_root + QLatin1Char('/') + name), qPrintable(name));
    QVERIFY(there(m_root + QStringLiteral("/.lbsave-l1nk00")));
    QVERIFY(there(m_root + QStringLiteral("/.lbsave-f0ld3r")));
    QCOMPARE(bytesOf(outside), QByteArray("not ours"));
}

void PlaylistLeftoversTest::aFolderReachedByALinkIsNotGoneInto()
{
    const QString elsewhere = m_dir->path() + QStringLiteral("/elsewhere");
    QVERIFY(put(elsewhere + QStringLiteral("/.lbsave-ab12cd"), "theirs"));
    QVERIFY(::symlink(QFile::encodeName(elsewhere).constData(),
                QFile::encodeName(m_root + QStringLiteral("/Linked")).constData())
        == 0);
    PlaylistStore store(m_root);
    QCOMPARE(store.removeLeftovers(), QStringList());
    QVERIFY(there(elsewhere + QStringLiteral("/.lbsave-ab12cd")));
}

void PlaylistLeftoversTest::aSpareIsHeldWhileItIsWritten()
{
    // Y-SAME: at the hook the new bytes are beside the file under the spare name; another
    // program's lock on it is refused (NM-SCRATCH-HOLD).
    QVERIFY(put(m_root + QStringLiteral("/List.m3u8"), "/music/a.flac\n"));
    PlaylistStore store(m_root);
    store.setSpareNames([] { return QStringLiteral("ab12cd"); });
    const QString spare = m_root + QStringLiteral("/.lbsave-ab12cd");
    int refused = 0;
    int called = 0;
    store.setBeforeReplace([&](const QString &) {
        ++called;
        const int fd = ::open(QFile::encodeName(spare).constData(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            if (::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK)
                ++refused;
            ::close(fd);
        }
    });
    QCOMPARE(store.append(QStringLiteral("List"), { QStringLiteral("/music/b.flac") }), 1);
    QCOMPARE(called, 1);
    QCOMPARE(refused, 1);
    QVERIFY(!there(spare));
    QCOMPARE(store.tracks(QStringLiteral("List")),
        QStringList({ QStringLiteral("/music/a.flac"), QStringLiteral("/music/b.flac") }));
}

QTEST_GUILESS_MAIN(PlaylistLeftoversTest)
#include "tst_playlist_leftovers.moc"
