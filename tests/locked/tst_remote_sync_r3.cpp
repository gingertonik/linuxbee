// LOCKED ACCEPTANCE TEST (N-1 round 3: what the review of round 2 found). Written by the planner, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test believed to be
// wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-SYNC and RM-ONLY, as round 3 words them). The review:
// logs/review-fix-n1r2-review.md. Every request goes to the fake server in this process. The one other
// address, 127.0.0.2, is this machine's own: no packet leaves it whatever the code does.
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <memory>
#include <optional>

#include "remote/remote.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

using Reshape = std::function<void(const QString &endpoint, QJsonObject *body)>;
Q_DECLARE_METATYPE(Reshape)

namespace {

std::optional<SyncReport> syncOnce(const Server &server, Catalogue &catalogue, int ms = 30000)
{
    Sync sync(server, &catalogue);
    std::optional<SyncReport> report;
    QObject::connect(&sync, &Sync::finished, &sync, [&report](const SyncReport &r) { report = r; });
    sync.start();
    QElapsedTimer t;
    t.start();
    while (!report && t.elapsed() < ms)
        QTest::qWait(10);
    return report;
}

// Sets `key` of the object at `outer` in an answer of `endpoint` to `value`.
Reshape inner(const QString &endpoint, const QString &outer, const QString &key, const QJsonValue &value)
{
    return [=](const QString &e, QJsonObject *body) {
        if (e != endpoint)
            return;
        QJsonObject o = body->value(outer).toObject();
        o.insert(key, value);
        body->insert(outer, o);
    };
}

Reshape whole(const QString &endpoint, const QString &outer, const QJsonValue &value)
{
    return [=](const QString &e, QJsonObject *body) {
        if (e == endpoint)
            body->insert(outer, value);
    };
}

// The first entry of the list at outer/key loses its id.
Reshape noId(const QString &endpoint, const QString &outer, const QString &key)
{
    return [=](const QString &e, QJsonObject *body) {
        if (e != endpoint)
            return;
        QJsonObject o = body->value(outer).toObject();
        QJsonArray list = o.value(key).toArray();
        if (list.isEmpty())
            return;
        QJsonObject first = list.first().toObject();
        first.remove(QStringLiteral("id"));
        list.replace(0, first);
        o.insert(key, list);
        body->insert(outer, o);
    };
}

}

class RemoteSyncRound3Test : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void init();
    void anAnswerOfAnyOtherShapeChangesNothing_data();
    void anAnswerOfAnyOtherShapeChangesNothing();
    void endlessNewSongsEnd();
    void endlessNewAlbumsEnd();
    void anEmptyOnlyListRefusesAnotherAddressOfThisMachine();

private:
    QTemporaryDir m_dir;
    int m_files = 0;
    QString freshPath() { return m_dir.filePath(QStringLiteral("remote-%1.db").arg(++m_files)); }
};

void RemoteSyncRound3Test::initTestCase()
{
    QVERIFY(m_dir.isValid());
}

void RemoteSyncRound3Test::init()
{
    qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); // RM-ONLY, as tests/CMakeLists.txt sets it
}

void RemoteSyncRound3Test::anAnswerOfAnyOtherShapeChangesNothing_data()
{
    QTest::addColumn<Reshape>("reshape");
    const QString s3 = QStringLiteral("search3"), r3 = QStringLiteral("searchResult3"), song = QStringLiteral("song");
    const QString al = QStringLiteral("getAlbumList2"), l2 = QStringLiteral("albumList2");
    QTest::newRow("searchResult3 null") << whole(s3, r3, QJsonValue::Null);
    QTest::newRow("searchResult3 a list") << whole(s3, r3, QJsonArray());
    QTest::newRow("searchResult3 a string") << whole(s3, r3, QStringLiteral("x"));
    QTest::newRow("song an object") << inner(s3, r3, song, QJsonObject { { QStringLiteral("id"), QStringLiteral("s0") } });
    QTest::newRow("song null") << inner(s3, r3, song, QJsonValue::Null);
    QTest::newRow("a song with no id") << noId(s3, r3, song);
    QTest::newRow("albumList2 null") << whole(al, l2, QJsonValue::Null);
    QTest::newRow("album a string") << inner(al, l2, QStringLiteral("album"), QStringLiteral("x"));
    QTest::newRow("an album with no id") << noId(al, l2, QStringLiteral("album"));
    QTest::newRow("playlists null") << whole(QStringLiteral("getPlaylists"), QStringLiteral("playlists"), QJsonValue::Null);
    QTest::newRow("playlist a string")
        << inner(QStringLiteral("getPlaylists"), QStringLiteral("playlists"), QStringLiteral("playlist"), QStringLiteral("x"));
    QTest::newRow("a playlist null") << whole(QStringLiteral("getPlaylist"), QStringLiteral("playlist"), QJsonValue::Null);
    // RM-SCAN must not be turned off by an answer without its object.
    QTest::newRow("scanStatus null") << whole(QStringLiteral("getScanStatus"), QStringLiteral("scanStatus"), QJsonValue::Null);
}

void RemoteSyncRound3Test::anAnswerOfAnyOtherShapeChangesNothing()
{
    // RM-SYNC round 3: an ok answer whose object is not an object, whose list is not a list, or with an
    // entry that has no id, is not an empty library: the pass stops, and nothing is stored or removed.
    QFETCH(Reshape, reshape);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    FakeSubsonic::Playlist p;
    p.id = QStringLiteral("p1");
    p.name = QStringLiteral("One");
    p.songIds = { QStringLiteral("s1"), QStringLiteral("s2") };
    fake.playlists.append(p);
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    const Server server { QStringLiteral("k1"), fake.url(), fake.key };
    const auto first = syncOnce(server, catalogue);
    QVERIFY(first && first->completed);
    const int songs = catalogue.songCount(), albums = catalogue.albumCount(), lists = catalogue.playlistCount();
    QCOMPARE(songs, 2500);
    QCOMPARE(lists, 1);
    fake.reshape = reshape;
    const auto report = syncOnce(server, catalogue);
    QVERIFY(report.has_value());
    QVERIFY2(!report->completed, "a pass over an answer of another shape completed");
    QCOMPARE(report->removed, 0);
    QCOMPARE(catalogue.songCount(), songs);
    QCOMPARE(catalogue.albumCount(), albums);
    QCOMPARE(catalogue.playlistCount(), lists);
}

void RemoteSyncRound3Test::endlessNewSongsEnd()
{
    // RM-SYNC round 3: a pass reads no more songs than getScanStatus counted, and a page. A server whose
    // every page holds new ids is not read for ever (2,664 requests and 1.9 GB in 30 s in the review).
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500); // getScanStatus says 2500
    auto next = std::make_shared<int>(0);
    fake.reshape = [next](const QString &e, QJsonObject *body) {
        if (e != QLatin1String("search3"))
            return;
        QJsonArray page;
        for (int i = 0; i < 1000; ++i) {
            const QString id = QStringLiteral("new%1").arg((*next)++);
            page.append(QJsonObject { { QStringLiteral("id"), id }, { QStringLiteral("title"), id } });
        }
        body->insert(QStringLiteral("searchResult3"), QJsonObject { { QStringLiteral("song"), page } });
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    // 10 s at most: without the bound the pass grows without end (1.9 GB in 30 s in the review).
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 10000);
    QVERIFY2(report.has_value(), qPrintable(QStringLiteral("no end after %1 pages").arg(fake.requestsTo(QStringLiteral("search3")).size())));
    QVERIFY(!report->completed);
    QVERIFY2(fake.requestsTo(QStringLiteral("search3")).size() <= 5, qPrintable(QString::number(fake.requestsTo(QStringLiteral("search3")).size())));
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound3Test::endlessNewAlbumsEnd()
{
    // RM-SYNC round 3: no more albums than the songs read, and a page.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(2500);
    auto next = std::make_shared<int>(0);
    fake.reshape = [next](const QString &e, QJsonObject *body) {
        if (e != QLatin1String("getAlbumList2"))
            return;
        QJsonArray page;
        for (int i = 0; i < 500; ++i) {
            const QString id = QStringLiteral("newalbum%1").arg((*next)++);
            page.append(QJsonObject { { QStringLiteral("id"), id }, { QStringLiteral("name"), id } });
        }
        body->insert(QStringLiteral("albumList2"), QJsonObject { { QStringLiteral("album"), page } });
    };
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    // 10 s at most: without the bound the pass grows without end (1.9 GB in 30 s in the review).
    const auto report = syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue, 10000);
    QVERIFY2(report.has_value(),
        qPrintable(QStringLiteral("no end after %1 pages").arg(fake.requestsTo(QStringLiteral("getAlbumList2")).size())));
    QVERIFY(!report->completed);
    QVERIFY2(fake.requestsTo(QStringLiteral("getAlbumList2")).size() <= 8,
        qPrintable(QString::number(fake.requestsTo(QStringLiteral("getAlbumList2")).size())));
    QCOMPARE(catalogue.songCount(), 0);
}

void RemoteSyncRound3Test::anEmptyOnlyListRefusesAnotherAddressOfThisMachine()
{
    // RM-ONLY: set and empty is 127.0.0.1, ::1 and localhost only, not "anything". The other address is
    // 127.0.0.2, loopback, which RM-HTTP allows: only RM-ONLY refuses it, and the oracle is its words, not
    // the network (round 2's row needed a packet to fail to leave the machine).
    qputenv("LINUXBEE_REMOTE_ONLY", "");
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.fill(5);
    QUrl other = fake.url();
    other.setHost(QStringLiteral("127.0.0.2"));
    Catalogue catalogue;
    QVERIFY(catalogue.open(freshPath(), QStringLiteral("k1"), nullptr));
    QVERIFY(syncOnce({ QStringLiteral("k1"), fake.url(), fake.key }, catalogue)->completed); // 127.0.0.1 is in
    const int asked = int(fake.requests.size());
    const auto report = syncOnce({ QStringLiteral("k1"), other, fake.key }, catalogue, 10000);
    QVERIFY(report.has_value());
    QVERIFY(!report->completed);
    QVERIFY2(report->refused.contains(QStringLiteral("LINUXBEE_REMOTE_ONLY")), qPrintable(report->refused));
    QCOMPARE(int(fake.requests.size()), asked);
}

QTEST_MAIN(RemoteSyncRound3Test)
#include "tst_remote_sync_r3.moc"
