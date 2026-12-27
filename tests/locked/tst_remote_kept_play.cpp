// LOCKED ACCEPTANCE TEST (N-9b2: a kept copy is what plays). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-KEPT, RM-PLAY).
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "playback/audioengine.h"
#include "remote/relay.h"
#include "remote/relaysource.h"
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

const PcmFormat kFormat { 44100, 2 };

// Records every byte. `instant`: takes what it is given at once. Otherwise holds at most `capacity` bytes
// until drain() (as tst_audioengine_join's).
class RecordingSink : public PcmSink {
public:
    bool instant = true;
    qint64 capacity = 88200;
    qint64 queued = 0;
    bool running = false;
    QList<QByteArray> sessions;

    bool start(const PcmFormat &) override
    {
        running = true;
        queued = 0;
        sessions.append(QByteArray());
        return true;
    }
    void stop() override
    {
        running = false;
        queued = 0;
    }
    void setPaused(bool) override { }
    qint64 bytesFree() const override
    {
        if (!running)
            return 0;
        return instant ? (1 << 20) : capacity - queued;
    }
    qint64 write(const char *data, qint64 bytes) override
    {
        const qint64 take = std::min(bytes, bytesFree());
        if (take <= 0)
            return 0;
        sessions.last().append(data, take);
        if (!instant)
            queued += take;
        return take;
    }
    bool idle() const override { return queued == 0; }
    qint64 queuedBytes() const override { return queued; }
    void drain(qint64 bytes) { queued -= std::min(bytes, queued); }
    QByteArray all() const
    {
        QByteArray out;
        for (const QByteArray &x : sessions)
            out += x;
        return out;
    }
};

QByteArray decode(const QString &path, qint64 startMs = 0)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), decodeArguments(path, startMs, kFormat));
    p.waitForFinished(30000);
    return p.readAllStandardOutput();
}

bool piece(const QString &path, qint64 from, qint64 to)
{
    return QProcess::execute(QStringLiteral("ffmpeg"),
               { QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
                   QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                   QStringLiteral("sine=frequency=441:sample_rate=44100:duration=10"), QStringLiteral("-ac"),
                   QStringLiteral("2"), QStringLiteral("-af"),
                   QStringLiteral("atrim=start_sample=%1:end_sample=%2").arg(from).arg(to), QStringLiteral("-c:a"),
                   QStringLiteral("flac"), path })
        == 0;
}

// (N-5b, after the proof) Seeded pink noise, `seconds` long, as FLAC: it does not compress to a few
// kilobytes as the sine does, so ffmpeg cannot hold the whole file from its first request, and a seek has
// to ask the relay by Range (the proof: a 50 KB sine was read whole and seeked in ffmpeg's own buffer).
bool noiseFile(const QString &path, int seconds)
{
    return QProcess::execute(QStringLiteral("ffmpeg"),
               { QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
                   QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                   QStringLiteral("anoisesrc=r=44100:d=%1:c=pink:a=0.3:seed=7").arg(seconds), QStringLiteral("-ac"),
                   QStringLiteral("2"), QStringLiteral("-c:a"), QStringLiteral("flac"), path })
        == 0;
}

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// A fake with s0 (a.flac's bytes), s1 (b.flac's) and s2 (c.flac's, the noise), the relay, and a RelaySource
// whose catalogue holds those three songs (their tags read from the files, as a sync would have stored them)
// and whose server snapshot holds the fake.
struct Remote {
    FakeSubsonic fake;
    Relay relay;
    QHash<QString, QString> files; // song id -> the local file of the same bytes
    std::shared_ptr<RelaySource> source; // and kept until the program ends: the engine reads the next song's tags on a thread of its own

    bool start(const QString &a, const QString &b, const QString &c)
    {
        if (!fake.listen() || !relay.listen())
            return false;
        fake.fill(3);
        fake.songs[0].audio = bytesOf(a);
        fake.songs[1].audio = bytesOf(b);
        fake.songs[2].audio = bytesOf(c);
        files.insert(s(u"s0"), a);
        files.insert(s(u"s1"), b);
        files.insert(s(u"s2"), c);
        const QHash<QString, QString> held = files;
        source = std::make_shared<RelaySource>(
            &relay,
            [held](const QString &key, const QString &song) -> std::optional<LibraryTrack> {
                if (key != QLatin1String("n1") || !held.contains(song))
                    return std::nullopt;
                LibraryTrack t;
                t.path = songUri(key, song);
                t.tags = readTags(held.value(song)).tags;
                return t;
            });
        source->setServers({ server() });
        static auto *const alive = new QList<std::shared_ptr<RelaySource>>;
        alive->append(source);
        return true;
    }
    Server server() const { return { s(u"n1"), fake.url(), fake.key }; }
    QString uri(const char16_t *song) const { return songUri(s(u"n1"), s(song)); }
    QList<FakeSubsonic::Request> streams(const QString &song) const
    {
        QList<FakeSubsonic::Request> out;
        for (const FakeSubsonic::Request &r : fake.requestsTo(s(u"stream")))
            if (r.query.queryItemValue(s(u"id")) == song)
                out.append(r);
        return out;
    }
};

}

class RemoteKeptPlayTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aKeptSongPlaysWithTheServerDown();
    void aJoinAndASeekOfKeptSongsAreExact();
    void aKeptSongAsksNothingOfTheServer();
    void aSongWithNoCopyGoesToTheRelay();
    void aCopyThatGoesIsNotOpenedAgain();

private:
    QTemporaryDir m_dir;
    QString a, b, c;
    QByteArray decA, decB;
};

void RemoteKeptPlayTest::initTestCase()
{
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1");
    QVERIFY(m_dir.isValid());
    a = m_dir.filePath(s(u"a.flac"));
    b = m_dir.filePath(s(u"b.flac"));
    QVERIFY(piece(a, 0, 123457)); // 2.8 s
    QVERIFY(piece(b, 123457, 211657)); // 2.0 s
    c = m_dir.filePath(s(u"c.flac"));
    QVERIFY(noiseFile(c, 30)); // about 1 MB; past 4 MiB of PCM, so ffmpeg is held alive (AE-MEMORY)
    decA = decode(a);
    decB = decode(b);
    QCOMPARE(decA.size(), qsizetype(123457 * 8));
    QCOMPARE(decB.size(), qsizetype(88200 * 8));
}

void RemoteKeptPlayTest::aKeptSongPlaysWithTheServerDown()
{
    // RM-KEPT: the copy is opened as a file, though its server is in no snapshot: its own samples, exactly; its length
    // from the catalogue.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.source->setServers({});
    const QString copy = a;
    r.source->setLocalCopies([&r, copy](const QString &path) { return path == r.uri(u"s0") ? copy : QString(); });
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    QSignalSpy duration(&engine, &AudioBackend::durationChanged);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count() + failed.count(), 1, 20000);
    QCOMPARE(failed.count(), 0);
    QVERIFY2(sink.all() == decA, "the samples are not the file's own");
    QCOMPARE(duration.first().at(0).toLongLong(), qint64(readTags(a).tags.audio.durationMs));
    QCOMPARE(r.fake.requests.size(), 0);
}

void RemoteKeptPlayTest::aJoinAndASeekOfKeptSongsAreExact()
{
    // RM-KEPT: gapless and seekable as local files are.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.source->setServers({});
    r.source->setLocalCopies([this, &r](const QString &path) {
        return path == r.uri(u"s0") ? a : path == r.uri(u"s1") ? b : path == r.uri(u"s2") ? c : QString();
    });
    {
        RecordingSink sink;
        FfmpegAudioBackend engine(&sink);
        engine.setRemoteSource(r.source.get());
        QSignalSpy ended(&engine, &AudioBackend::ended);
        QSignalSpy failed(&engine, &AudioBackend::failed);
        engine.load(r.uri(u"s0"));
        engine.setNext(r.uri(u"s1"), 1.0, 7);
        engine.play();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count() + failed.count(), 1, 20000);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(sink.sessions.size(), 1);
        QVERIFY2(sink.all() == decA + decB, "the bytes across the join are not the two decodes end to end");
    }
    RecordingSink sink;
    sink.instant = false;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s2"));
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.queued > 0, 10000);
    engine.seek(5000);
    QElapsedTimer t;
    t.start();
    while (ended.isEmpty() && failed.isEmpty() && t.elapsed() < 20000) {
        sink.drain(4400);
        QTest::qWait(2);
    }
    QCOMPARE(failed.count(), 0);
    QCOMPARE(ended.count(), 1);
    QVERIFY2(sink.all().endsWith(decode(c, 5000)), "what plays after the seek is not the file's decode from 5 s");
    QCOMPARE(r.fake.requests.size(), 0);
}

void RemoteKeptPlayTest::aKeptSongAsksNothingOfTheServer()
{
    // RM-KEPT: with the server there, a kept song is still opened from the drive, and its head is not prefetched; what
    // was opened never failed, and letting go of it is harmless. A key the server refused does not stop it.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.source->setLocalCopies([this, &r](const QString &path) { return path == r.uri(u"s0") ? a : QString(); });
    r.source->prefetch(r.uri(u"s0"));
    QTest::qWait(300);
    QString error;
    const QString opened = r.source->open(r.uri(u"s0"), &error);
    QCOMPARE(opened, a);
    QVERIFY(error.isEmpty());
    QVERIFY(r.source->failure(opened).isEmpty());
    r.source->release(opened);
    QVERIFY(QFile::exists(a));
    QCOMPARE(r.source->open(r.uri(u"s0"), &error), a);
    QCOMPARE(r.fake.requests.size(), 0);
    r.fake.authError = 40;
    r.source->prefetch(r.uri(u"s1")); // refused
    QTRY_VERIFY(r.relay.refused(r.server()));
    QCOMPARE(r.source->open(r.uri(u"s0"), &error), a);
}

void RemoteKeptPlayTest::aSongWithNoCopyGoesToTheRelay()
{
    // RM-KEPT: no copy, no function at all, or an answer that is not an absolute path of a file that is there: the
    // relay's address, as before.
    Remote r;
    QVERIFY(r.start(a, b, c));
    QString error;
    QVERIFY(r.source->open(r.uri(u"s0"), &error).startsWith(s(u"http://127.0.0.1:")));
    for (const QString &answer : { QString(), s(u"a.flac"), m_dir.filePath(s(u"not-there.flac")), m_dir.path(), r.uri(u"s0") }) {
        r.source->setLocalCopies([answer](const QString &) { return answer; });
        QVERIFY2(r.source->open(r.uri(u"s0"), &error).startsWith(s(u"http://127.0.0.1:")), qPrintable(answer));
    }
    r.source->setLocalCopies([this](const QString &) { return a; });
    QVERIFY(r.source->open(s(u"/etc/hostname"), &error).isEmpty()); // no remote song: as before, nothing
    r.source->setLocalCopies({});
    QVERIFY(r.source->open(r.uri(u"s0"), &error).startsWith(s(u"http://127.0.0.1:")));
}

void RemoteKeptPlayTest::aCopyThatGoesIsNotOpenedAgain()
{
    // RM-KEPT: the album is unpinned while its song plays: the copy is asked for at every start of ffmpeg, so a seek
    // goes on from the server.
    Remote r;
    QVERIFY(r.start(a, b, c));
    bool there = true;
    r.source->setLocalCopies([this, &there](const QString &) { return there ? c : QString(); });
    RecordingSink sink;
    sink.instant = false;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s2"));
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.queued > 0, 10000);
    QCOMPARE(r.streams(s(u"s2")).size(), 0);
    there = false;
    engine.seek(5000);
    QElapsedTimer t;
    t.start();
    while (ended.isEmpty() && failed.isEmpty() && t.elapsed() < 20000) {
        sink.drain(4400);
        QTest::qWait(2);
    }
    QCOMPARE(failed.count(), 0);
    QVERIFY2(sink.all().endsWith(decode(c, 5000)), "what plays after the seek is not the file's decode from 5 s");
    QVERIFY(!r.streams(s(u"s2")).isEmpty());
}

QTEST_GUILESS_MAIN(RemoteKeptPlayTest)
#include "tst_remote_kept_play.moc"
