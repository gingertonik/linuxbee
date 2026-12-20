// LOCKED ACCEPTANCE TEST (N-5b: the audio engine plays a remote track through the relay). Written by the
// planner, not the builder. The builder makes these pass by changing src/, never by editing this file. A
// test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-PLAY, RM-RESUME, RM-PREFETCH) and docs/spec/audio-engine.md. The
// server is the fake (LINUXBEE_REMOTE_ONLY is 127.0.0.1), serving FLAC files ffmpeg makes here, as the gapless
// tests do: a 441 Hz sine cut off its frame edges, so a dropped or repeated sample shows in the bytes. What
// the engine plays is compared with ffmpeg's own decode of the same file read from disk.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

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

// The command lines of this process's children named ffmpeg, as /proc has them (arguments joined by spaces).
QStringList ffmpegChildren()
{
    QStringList out;
    const QString me = QString::number(::getpid());
    for (const QString &pid : QDir(s(u"/proc")).entryList(QDir::Dirs)) {
        bool number = false;
        pid.toInt(&number);
        if (!number)
            continue;
        QFile stat(s(u"/proc/") + pid + s(u"/stat"));
        if (!stat.open(QIODevice::ReadOnly))
            continue;
        const QByteArray line = stat.readAll();
        const QList<QByteArray> fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
        if (QString::fromLatin1(fields.value(1)) != me)
            continue;
        QFile cmd(s(u"/proc/") + pid + s(u"/cmdline"));
        if (!cmd.open(QIODevice::ReadOnly))
            continue;
        QByteArray args = cmd.readAll();
        args.replace('\0', ' ');
        if (args.contains("ffmpeg"))
            out.append(QString::fromUtf8(args));
    }
    return out;
}

// A fake with s0 (a.flac's bytes), s1 (b.flac's) and s2 (c.flac's, the noise), the relay, and a RelaySource
// whose catalogue holds those three songs (their tags read from the files, as a sync would have stored them)
// and whose server snapshot holds the fake.
struct Remote {
    FakeSubsonic fake;
    Relay relay;
    QHash<QString, QString> files; // song id -> the local file of the same bytes
    std::unique_ptr<RelaySource> source;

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
        source = std::make_unique<RelaySource>(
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

class AudioEngineRemoteTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void aRemoteSongIsItsOwnBytes();
    void aJoinOfTwoRemoteSongsIsExact();
    void aSeekAsksTheRelayByRange();
    void aShortBreakIsPlayedThroughOnce();
    void aLongBreakFailsAndNeverEnds();
    void theKeyIsInNoArgumentOfFfmpeg();
    void aSongNoCatalogueHoldsFails();
    void withNoSourceARemotePathFails();
    void aRefusedKeyIsSaidAndAskedOnce();
    void everyAddressIsReleased();
    void aSongGoneFromTheServerIsSaidSo();
    void aServerNotInTheSnapshotIsNotReached();

private:
    QTemporaryDir m_dir;
    QString a, b, c;
    QByteArray decA, decB;
};

void AudioEngineRemoteTest::initTestCase()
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

void AudioEngineRemoteTest::aRemoteSongIsItsOwnBytes()
{
    // RM-PLAY: the song's samples, exactly; its length from the catalogue; the server asked for its bytes.
    Remote r;
    QVERIFY(r.start(a, b, c));
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QVERIFY(engine.playsRemote());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    QSignalSpy duration(&engine, &AudioBackend::durationChanged);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(failed.count(), 0);
    QVERIFY(!duration.isEmpty());
    QCOMPARE(duration.first().at(0).toLongLong(), qint64(readTags(a).tags.audio.durationMs));
    QCOMPARE(sink.all().size(), decA.size());
    QVERIFY2(sink.all() == decA, "the samples are not the file's own");
    QVERIFY(!r.streams(s(u"s0")).isEmpty());
}

void AudioEngineRemoteTest::aJoinOfTwoRemoteSongsIsExact()
{
    // RM-PLAY, AE-JOIN, RM-PREFETCH: a remote next file joins as a local one does, in one session, exactly;
    // its head is asked for when it is named.
    Remote r;
    QVERIFY(r.start(a, b, c));
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy advanced(&engine, &AudioBackend::advanced);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s0"));
    engine.setNext(r.uri(u"s1"), 1.0, 7);
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(advanced.count(), 1);
    QCOMPARE(advanced.first().at(0).toULongLong(), quint64(7));
    QCOMPARE(sink.sessions.size(), 1);
    const QByteArray expected = decA + decB;
    QCOMPARE(sink.all().size(), expected.size());
    QVERIFY2(sink.all() == expected, "the bytes across the join are not the two decodes end to end");
    bool headAsked = false;
    for (const FakeSubsonic::Request &x : r.streams(s(u"s1")))
        headAsked = headAsked || x.range == QByteArray("bytes=0-1048575");
    QVERIFY(headAsked);
}

void AudioEngineRemoteTest::aSeekAsksTheRelayByRange()
{
    // RM-PLAY, AE-SEEK: a seek is a new ffmpeg at -ss on a fresh address; the relay is asked by Range, and
    // what plays after the seek is the file's own decode from there. (On the noise: see noiseFile.)
    Remote r;
    QVERIFY(r.start(a, b, c));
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
    const QByteArray after = decode(c, 5000);
    QVERIFY(!after.isEmpty());
    QVERIFY2(sink.all().endsWith(after), "what plays after the seek is not the file's decode from 5 s");
    bool ranged = false;
    for (const FakeSubsonic::Request &x : r.streams(s(u"s2")))
        ranged = ranged || (x.range.startsWith("bytes=") && !x.range.startsWith("bytes=0-"));
    QVERIFY(ranged);
}

void AudioEngineRemoteTest::aShortBreakIsPlayedThroughOnce()
{
    // RM-RESUME, RM-PLAY: the server breaks at 40 % and refuses for 2 s; the relay resumes, the samples are
    // exact, and the file ends once, with no failure.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.fake.cutAtPercent = 40;
    r.fake.refuseForMs = 2000;
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 20000);
    QCOMPARE(failed.count(), 0);
    QVERIFY2(sink.all() == decA, "the samples across the break are not the file's own");
}

void AudioEngineRemoteTest::aLongBreakFailsAndNeverEnds()
{
    // RM-PLAY, RM-RESUME (the N-5a review's item 1): a break past the resume time cuts the relay's answer;
    // however ffmpeg ends, the file fails with the source's words, and never ends (so it is never counted).
    // The test shortens 15 s to 1.5 s, and the refusal to 4 s.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.relay.setResumeMs(1500);
    r.fake.cutAtPercent = 40;
    r.fake.refuseForMs = 4000;
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 15000);
    QCOMPARE(failed.first().at(0).toString(), s(u"The server could not be reached."));
    QTest::qWait(500);
    QCOMPARE(ended.count(), 0);
    QVERIFY(sink.all().size() < decA.size());
}

void AudioEngineRemoteTest::theKeyIsInNoArgumentOfFfmpeg()
{
    // RM-PLAY: while a remote file plays, ffmpeg's command line (as any process reads it in /proc) holds a
    // relay address and not the key.
    Remote r;
    QVERIFY(r.start(a, b, c));
    RecordingSink sink;
    sink.instant = false; // held full: ffmpeg waits, alive
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    // (round 2) the 30 s noise: it decodes past the 4 MiB at which the engine holds ffmpeg (AE-MEMORY), so
    // ffmpeg is alive when the row looks. a.flac decoded whole before that under ASan (the review: 14 of 20).
    engine.load(r.uri(u"s2"));
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(sink.queued >= sink.capacity, 10000);
    const QStringList lines = ffmpegChildren();
    QVERIFY2(!lines.isEmpty(), "no ffmpeg child found while playing");
    bool relayed = false;
    for (const QString &line : lines) {
        QVERIFY2(!line.contains(r.fake.key), qPrintable(line));
        QVERIFY2(!line.contains(r.fake.url().toString()), qPrintable(line));
        relayed = relayed || line.contains(s(u"http://127.0.0.1:%1/").arg(r.relay.port()));
    }
    QVERIFY(relayed);
    engine.stop();
}

void AudioEngineRemoteTest::aSongNoCatalogueHoldsFails()
{
    // RM-PLAY: no catalogue holds s9: it fails with the words, and the server is asked nothing.
    Remote r;
    QVERIFY(r.start(a, b, c));
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s9"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
    QCOMPARE(failed.first().at(0).toString(), s(u"The song is not in Navidrome's catalogue."));
    QCOMPARE(ended.count(), 0);
    QVERIFY(r.fake.requestsTo(s(u"stream")).isEmpty());
}

void AudioEngineRemoteTest::withNoSourceARemotePathFails()
{
    // RM-PLAY, RM-READ: an engine with no source does not play remote; a remote path fails with RM-READ's
    // words, and no ffmpeg is started for it.
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    QVERIFY(!engine.playsRemote());
    QSignalSpy ended(&engine, &AudioBackend::ended);
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(songUri(s(u"n1"), s(u"s0")));
    engine.play();
    QVERIFY(ffmpegChildren().isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
    QCOMPARE(failed.first().at(0).toString(), s(u"Navidrome songs cannot be played yet."));
    QCOMPARE(ended.count(), 0);
}

void AudioEngineRemoteTest::aRefusedKeyIsSaidAndAskedOnce()
{
    // RM-PLAY, RM-AUTH (the proof's item 7): the server refuses the key. The first play fails with RM-AUTH's
    // words; the relay holds the refusal (Relay::refused), and a second play fails with the same words with no
    // request at all.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.fake.authError = 44;
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy failed(&engine, &AudioBackend::failed);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
    QCOMPARE(failed.at(0).at(0).toString(), s(u"Navidrome refused the key."));
    QVERIFY(r.relay.refused(r.server()));
    const qsizetype asked = r.fake.requestsTo(s(u"stream")).size();
    QCOMPARE(asked, qsizetype(1));
    engine.load(r.uri(u"s1"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 2, 10000);
    QCOMPARE(failed.at(1).at(0).toString(), s(u"Navidrome refused the key."));
    QCOMPARE(r.fake.requestsTo(s(u"stream")).size(), asked);
    QCOMPARE(ended.count(), 0);
}

void AudioEngineRemoteTest::aServerNotInTheSnapshotIsNotReached()
{
    // RM-PLAY (the proof's item 4): the source plays only from the servers in its snapshot. Emptied, a play
    // fails with the words, and the server is asked nothing.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.source->setServers({});
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy failed(&engine, &AudioBackend::failed);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
    QCOMPARE(failed.first().at(0).toString(), s(u"The server could not be reached."));
    QVERIFY(r.fake.requestsTo(s(u"stream")).isEmpty());
}

namespace {

// (round 2) A source over the relay source that keeps every address it opened and released.
class Recording : public RemoteSource {
public:
    explicit Recording(RemoteSource *in)
        : in(in)
    {
    }
    QString open(const QString &path, QString *error) override
    {
        const QString a = in->open(path, error);
        QMutexLocker hold(&lock);
        if (!a.isEmpty())
            opened.append(a);
        return a;
    }
    QString failure(const QString &a) const override { return in->failure(a); }
    void release(const QString &a) override
    {
        {
            QMutexLocker hold(&lock);
            released.append(a);
        }
        in->release(a);
    }
    void prefetch(const QString &path) override { in->prefetch(path); }
    ReadResult tags(const QString &path) const override { return in->tags(path); }
    QStringList openNow() const
    {
        QMutexLocker hold(&lock);
        QStringList out;
        for (const QString &a : opened)
            if (!released.contains(a))
                out.append(a);
        return out;
    }
    qsizetype openedCount() const
    {
        QMutexLocker hold(&lock);
        return opened.size();
    }
    RemoteSource *in;
    mutable QMutex lock;
    QStringList opened, released;
};

int statusOf(const QString &address)
{
    QNetworkAccessManager net;
    QNetworkReply *reply = net.get(QNetworkRequest(QUrl(address)));
    QSignalSpy done(reply, &QNetworkReply::finished);
    done.wait(5000);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    reply->abort();
    delete reply;
    return status;
}

}

void AudioEngineRemoteTest::everyAddressIsReleased()
{
    // RM-PLAY (round 2, the review's X3): every address the engine opens is released when its ffmpeg is done
    // with it: after a seek, a next file, and a stop. A released address answers 404.
    Remote r;
    QVERIFY(r.start(a, b, c));
    Recording rec(r.source.get());
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(&rec);
    QSignalSpy position(&engine, &AudioBackend::positionChanged);
    engine.load(r.uri(u"s2"));
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(position.count() > 0, 10000);
    engine.seek(5000);
    QTRY_VERIFY_WITH_TIMEOUT(rec.openedCount() >= 2, 10000);
    QTest::qWait(300);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_VERIFY_WITH_TIMEOUT(rec.openedCount() >= 3, 10000);
    QTest::qWait(300);
    engine.stop();
    QTRY_VERIFY2_WITH_TIMEOUT(rec.openNow().isEmpty(), qPrintable(rec.openNow().join(u' ')), 5000);
    for (const QString &address : rec.opened)
        QCOMPARE(statusOf(address), 404);
}

void AudioEngineRemoteTest::aSongGoneFromTheServerIsSaidSo()
{
    // RM-RELAY (round 2): the catalogue holds s0, but the server no longer does (it answers Subsonic's error 70,
    // "the requested data was not found"). The words say so, not that the server could not be reached.
    Remote r;
    QVERIFY(r.start(a, b, c));
    r.fake.songs.removeFirst(); // s0
    RecordingSink sink;
    FfmpegAudioBackend engine(&sink);
    engine.setRemoteSource(r.source.get());
    QSignalSpy failed(&engine, &AudioBackend::failed);
    QSignalSpy ended(&engine, &AudioBackend::ended);
    engine.load(r.uri(u"s0"));
    engine.play();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
    QCOMPARE(failed.first().at(0).toString(), s(u"The song is no longer on the server."));
    QCOMPARE(ended.count(), 0);
    QVERIFY(!r.relay.refused(r.server()));
}

QTEST_MAIN(AudioEngineRemoteTest)
#include "tst_audioengine_remote.moc"
