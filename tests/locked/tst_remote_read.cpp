// LOCKED ACCEPTANCE TEST (N4-LOCKS: RM-READ, a remote path is never read as a local file). Written by the
// planner, from the N-4 review's finding (logs/review-fix-n4-review.md §2: activating a remote row made the
// tag reader open `./navidrome:/n1/song/s20`, the URI with its `//` cleaned, as a local file). The builder
// makes these pass by changing src/, never by editing this file. A test believed to be wrong is reported,
// with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-READ). Each row first plants a real file at the place the cleaned
// URI names, relative to the working folder, and reads it there by its absolute path (the control: the plant
// is readable). Then the remote spellings must read nothing.
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "covers/cover.h"
#include "playback/player.h"
#include "playback/playqueue.h"
#include "remote/remote.h"
#include "tags/tagreader.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// What the window has held since N-4: a well-formed track URI, the same in capitals, and the cleaned
// spelling a file API makes of it (`//` folded to `/`), which is a relative path into the working folder.
QStringList remoteSpellings()
{
    return { remote::songUri(s(u"n1"), s(u"s1")), s(u"NAVIDROME://n1/song/s1"), s(u"navidrome:/n1/song/s1") };
}

class Tape : public AudioBackend {
    Q_OBJECT
public:
    QStringList log;
    void load(const QString &path) override { log.append(QStringLiteral("load ") + path); }
    void play() override { log.append(QStringLiteral("play")); }
    void pause() override { log.append(QStringLiteral("pause")); }
    void stop() override { log.append(QStringLiteral("stop")); }
    void seek(qint64) override { }
    void setVolume(double) override { }
    void setNext(const QString &path, double, quint64) override { log.append(QStringLiteral("next ") + path); }
    void clearNext() override { log.append(QStringLiteral("clear")); }
};

// The working folder holds `navidrome:/n1/song/s1` (a real FLAC) and `navidrome:/n1/song/cover.jpg`.
struct Planted {
    QTemporaryDir dir;
    QString before = QDir::currentPath();
    QString song;
    Planted()
    {
        QDir(dir.path()).mkpath(s(u"navidrome:/n1/song"));
        song = dir.path() + s(u"/navidrome:/n1/song/s1");
        if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), song))
            QTest::qFail("could not plant the song", __FILE__, __LINE__);
        QFile cover(dir.path() + s(u"/navidrome:/n1/song/cover.jpg"));
        if (!cover.open(QIODevice::WriteOnly))
            QTest::qFail("could not plant the cover", __FILE__, __LINE__);
        cover.write(QByteArray::fromHex("ffd8ffe000104a46494600010100000100010000ffd9"));
        cover.close();
        QDir::setCurrent(dir.path());
    }
    ~Planted() { QDir::setCurrent(before); }
};

}

class RemoteReadTest : public QObject {
    Q_OBJECT
private slots:
    void theTagReaderReadsNoRemotePath();
    void noCoverIsFoundForARemotePath();
    void thePlayerGivesNoRemotePathToItsBackend();
    void thePlayerNamesNoRemotePathAsTheNext();
};

void RemoteReadTest::theTagReaderReadsNoRemotePath()
{
    Planted p;
    QCOMPARE(int(readTags(p.song).status), int(ReadResult::Status::Ok)); // the control
    for (const QString &path : remoteSpellings()) {
        const ReadResult r = readTags(path);
        QVERIFY2(r.status != ReadResult::Status::Ok, qPrintable(path));
        QVERIFY2(r.tags.fields.isEmpty() && r.tags.format.isEmpty(), qPrintable(path));
    }
}

void RemoteReadTest::noCoverIsFoundForARemotePath()
{
    Planted p;
    const CoverOptions files { { Cover::Source::File, Cover::Source::Embedded }, true, true };
    QVERIFY(findCover(p.song, files).source != Cover::Source::None); // the control
    for (const QString &path : remoteSpellings()) {
        const Cover c = findCover(path, files);
        QVERIFY2(c.source == Cover::Source::None, qPrintable(path + s(u" found ") + c.file));
        QVERIFY(c.data.isEmpty());
    }
}

void RemoteReadTest::thePlayerGivesNoRemotePathToItsBackend()
{
    // RM-READ: a remote entry is not loaded; it fails as X-ERROR does, with RM-READ's words, and the player
    // moves on to the next, which plays.
    Planted p;
    PlayQueue queue;
    Tape tape;
    Player player(&queue, &tape);
    QSignalSpy errors(&player, &Player::playbackError);
    const QString uri = remote::songUri(s(u"n1"), s(u"s1"));
    queue.playNow({ uri, p.song }, 0);
    QTRY_VERIFY_WITH_TIMEOUT(tape.log.contains(QStringLiteral("load ") + p.song), 5000);
    for (const QString &line : tape.log)
        QVERIFY2(!remote::claimsRemote(line.section(u' ', 1)), qPrintable(line));
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.at(0).at(0).toString(), uri);
    QCOMPARE(errors.at(0).at(1).toString(), s(u"Navidrome songs cannot be played yet."));
    // Nothing left to play but remote entries: each fails once, and the player stops (X-ERROR 3).
    tape.log.clear();
    errors.clear();
    queue.playNow({ remote::songUri(s(u"n1"), s(u"s2")), remote::songUri(s(u"n1"), s(u"s3")) }, 0);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), Player::State::Stopped, 5000);
    QTest::qWait(100);
    QCOMPARE(errors.size(), 2);
    for (const QString &line : tape.log)
        QVERIFY2(!remote::claimsRemote(line.section(u' ', 1)), qPrintable(line));
}

void RemoteReadTest::thePlayerNamesNoRemotePathAsTheNext()
{
    // RM-READ, AE-NEXT: a local track followed by a remote one names no next file.
    Planted p;
    PlayQueue queue;
    Tape tape;
    Player player(&queue, &tape);
    queue.playNow({ p.song, remote::songUri(s(u"n1"), s(u"s1")) }, 0);
    QTRY_VERIFY_WITH_TIMEOUT(tape.log.contains(QStringLiteral("play")), 5000);
    QVERIFY(tape.log.contains(QStringLiteral("load ") + p.song));
    for (const QString &line : tape.log)
        QVERIFY2(!line.startsWith(QStringLiteral("next ")), qPrintable(line));
}

QTEST_MAIN(RemoteReadTest)
#include "tst_remote_read.moc"
