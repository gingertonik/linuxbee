// LOCKED ACCEPTANCE TEST (SAFE-COPY: the copy a save makes is a new file made by the save alone,
// never written through or over anything at its name; the disk shares the bytes where it can).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by
// editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-safe-save.md (WS-COPY). The review of LOCK-WHOLE: QFile::copy does
// not make its file exclusively, so a link planted at the copy's name had the music file written
// through it. Every file is made here, in a folder of the test's own.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <cerrno>

#include <fcntl.h>
#include <unistd.h>

#include "tags/savecopy.h"
#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// basic.wav with an INFO chunk before data: a first write of it through TagUndo makes the trial.
QByteArray wavWithInfo()
{
    const QByteArray wav = bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.wav"));
    QByteArray body;
    qsizetype at = 12;
    while (at + 8 <= wav.size()) {
        const quint32 n = qFromLittleEndian<quint32>(wav.constData() + at + 4);
        const qsizetype next = qMin(wav.size(), at + 8 + qsizetype(n) + qsizetype(n & 1u));
        if (wav.mid(at, 4) == "data") {
            const QByteArray item = QByteArray("INAM") + le32(11) + QByteArray("info title") + '\0' + '\0';
            const QByteArray info = QByteArray("INFO") + item;
            body += QByteArray("LIST") + le32(quint32(info.size())) + info;
        }
        body += wav.mid(at, next - at);
        at = next;
    }
    return QByteArray("RIFF") + le32(quint32(body.size() + 4)) + "WAVE" + body;
}

// The real calls, each new file's open recorded with its flags, the clones and reads counted.
struct Recorder {
    struct Made {
        QString path;
        int flags = 0;
    };
    QList<Made> made;
    int clones = 0;
    int reads = 0;
    tags::CopyIo io;

    Recorder()
    {
        const tags::CopyIo real;
        io.open = [this, real](const char *path, int flags, mode_t mode) {
            if (flags & O_CREAT)
                made.append({ QFile::decodeName(path), flags });
            return real.open(path, flags, mode);
        };
        io.clone = [this, real](int to, int from) {
            ++clones;
            return real.clone(to, from);
        };
        io.read = [this, real](int fd, void *buffer, size_t size) {
            ++reads;
            return real.read(fd, buffer, size);
        };
    }
};

bool exclusive(int flags)
{
    return (flags & O_CREAT) && (flags & O_EXCL) && (flags & O_NOFOLLOW);
}

}

class TagSaveCopyTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void aFileAtTheCopysNameIsLeftAlone();
    void aLinkAtTheCopysNameIsNotWrittenThrough();
    void theDiskIsAskedToShareTheBytesFirst();
    void bytesAreCopiedWhereTheDiskCannotShare();
    void aFailedCopyTakesAwayOnlyItsOwnFile();
    void aSaveMakesItsCopyThisWay();
    void theTrialMakesItsSpareThisWay();

private:
    QString place(const char *name);
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagSaveCopyTest::init()
{
    QVERIFY(m_dir.isValid());
}

void TagSaveCopyTest::cleanup()
{
    tags::setSaveCopyIo(nullptr);
}

QString TagSaveCopyTest::place(const char *name)
{
    const QString folder = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    QDir().mkpath(folder);
    return folder + QLatin1Char('/') + QLatin1String(name);
}

void TagSaveCopyTest::aFileAtTheCopysNameIsLeftAlone()
{
    const QString from = place("a.mp3");
    put(from, "the music file");
    const QString to = QFileInfo(from).absolutePath() + QStringLiteral("/a.mp3.lbsave-ABCDEF");
    put(to, "another program's file");
    QVERIFY(!tags::copyToNewFile(from, to).isEmpty());
    QCOMPARE(bytesOf(to), QByteArray("another program's file"));
    QCOMPARE(bytesOf(from), QByteArray("the music file"));
}

void TagSaveCopyTest::aLinkAtTheCopysNameIsNotWrittenThrough()
{
    const QString from = place("a.mp3");
    put(from, "the music file");
    const QString victim = QFileInfo(from).absolutePath() + QStringLiteral("/victim");
    put(victim, "a file the save must not touch");
    const QString to = QFileInfo(from).absolutePath() + QStringLiteral("/a.mp3.lbsave-ABCDEF");
    QVERIFY(QFile::link(victim, to));
    QVERIFY(!tags::copyToNewFile(from, to).isEmpty());
    QCOMPARE(bytesOf(victim), QByteArray("a file the save must not touch"));
    QCOMPARE(QFileInfo(to).symLinkTarget(), QFileInfo(victim).absoluteFilePath());
}

void TagSaveCopyTest::theDiskIsAskedToShareTheBytesFirst()
{
    // WS-COPY: a disk that shares the bytes (here a stand-in that answers yes, having copied them
    // itself) is asked first, and no byte is read.
    const QString from = place("a.mp3");
    put(from, QByteArray(300000, 'm'));
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    Recorder r;
    const tags::CopyIo real;
    r.io.clone = [&r, real](int to, int from) {
        ++r.clones;
        QByteArray buffer(4096, '\0');
        ssize_t n = 0;
        while ((n = ::read(from, buffer.data(), size_t(buffer.size()))) > 0)
            if (::write(to, buffer.constData(), size_t(n)) != n)
                return -1;
        return 0;
    };
    QCOMPARE(tags::copyToNewFile(from, to, r.io), QString());
    QCOMPARE(r.clones, 1);
    QCOMPARE(r.reads, 0);
    QCOMPARE(bytesOf(to), bytesOf(from));
    QCOMPARE(r.made.size(), 1);
    QVERIFY(exclusive(r.made.first().flags));
}

void TagSaveCopyTest::bytesAreCopiedWhereTheDiskCannotShare()
{
    const QString from = place("a.mp3");
    put(from, QByteArray(3 * 1024 * 1024 + 7, 'm'));
    const QString to = from + QStringLiteral(".lbsave-ABCDEF");
    Recorder r;
    r.io.clone = [&r](int, int) {
        ++r.clones;
        errno = EOPNOTSUPP;
        return -1;
    };
    QCOMPARE(tags::copyToNewFile(from, to, r.io), QString());
    QCOMPARE(r.clones, 1);
    QVERIFY(r.reads > 0);
    QCOMPARE(bytesOf(to), bytesOf(from));
}

void TagSaveCopyTest::aFailedCopyTakesAwayOnlyItsOwnFile()
{
    // A disk full half-way: the copy made here goes. Then the same, but another program has put a
    // file of its own at the name meanwhile: that file stays.
    for (const bool stranger : { false, true }) {
        const QString from = place("a.mp3");
        put(from, QByteArray(3 * 1024 * 1024, 'm'));
        const QString to = from + QStringLiteral(".lbsave-ABCDEF");
        const QString other = from + QStringLiteral(".other");
        put(other, "another program's file");
        tags::CopyIo io;
        io.clone = [](int, int) {
            errno = EOPNOTSUPP;
            return -1;
        };
        int writes = 0;
        io.write = [&](int fd, const void *buffer, size_t size) -> ssize_t {
            if (++writes == 2) {
                if (stranger
                    && ::rename(QFile::encodeName(other).constData(), QFile::encodeName(to).constData())
                        != 0)
                    QTest::qFail("could not put the stranger's file at the name", __FILE__, __LINE__);
                errno = ENOSPC;
                return -1;
            }
            return ::write(fd, buffer, size);
        };
        QCOMPARE(tags::copyToNewFile(from, to, io), QStringLiteral("the disk is full"));
        if (stranger)
            QCOMPARE(bytesOf(to), QByteArray("another program's file"));
        else
            QVERIFY(!QFileInfo::exists(to));
    }
}

void TagSaveCopyTest::aSaveMakesItsCopyThisWay()
{
    // A plain save of an MP3 makes one copy, of the file, exclusively, the disk asked first.
    const QString path = place("a.mp3");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"), path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    Recorder r;
    tags::setSaveCopyIo(&r.io);
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    QCOMPARE(int(writeTags(path, change).status), int(WriteResult::Status::Ok));
    QCOMPARE(r.made.size(), 1);
    QVERIFY(exclusive(r.made.first().flags));
    QCOMPARE(QFileInfo(r.made.first().path).absolutePath(), QFileInfo(path).absolutePath());
    QVERIFY(QFileInfo(r.made.first().path).fileName().startsWith(QStringLiteral(".lbsave-")));
    QCOMPARE(r.clones, 1);
}

void TagSaveCopyTest::theTrialMakesItsSpareThisWay()
{
    // A first write of a WAV with an INFO chunk through TagUndo tries its Undo first: three copies
    // (the save's, the spare, and the spare's own save's), every one made this way.
    const QString path = place("w.wav");
    put(path, wavWithInfo());
    Recorder r;
    tags::setSaveCopyIo(&r.io);
    QTemporaryDir scratch;
    TagUndo undo(scratch.path());
    undo.begin(QStringLiteral("a change"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Title"), { QStringLiteral("a new title") });
    QCOMPARE(int(undo.write(path, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(r.made.size(), 3);
    for (const Recorder::Made &one : std::as_const(r.made))
        QVERIFY2(exclusive(one.flags), qPrintable(one.path));
    QCOMPARE(r.clones, 3);
}

QTEST_MAIN(TagSaveCopyTest)
#include "tst_tagsave_copy.moc"
