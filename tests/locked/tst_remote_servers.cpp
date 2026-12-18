// LOCKED ACCEPTANCE TEST (N-2: the servers and their keys). Written by the planner, not the builder. The
// builder makes these pass by changing src/, never by editing this file. A test believed to be wrong is
// reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-KEYS, RM-SAVE, RM-CHECK). Design: logs/design-14-navidrome.md
// §6. The key store is MemoryKeyStore (the window's QtKeychain store cannot be reached on a machine with
// no keyring, so it is the review's to check by hand); the settings are an ini file of the test's own;
// every request goes to the fake server (RM-ONLY is 127.0.0.1).
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

#include "support/fakesubsonic.h"
#include "remote/servers.h"

using namespace linuxbee::remote;
using linuxbee::test::FakeSubsonic;

namespace {

struct CheckResult {
    bool ok = false;
    bool keyRefused = false;
    QString words;
};

std::optional<CheckResult> checkOnce(const Server &server, int timeoutMs = 0)
{
    Check check(server);
    if (timeoutMs > 0)
        check.setTimeoutMs(timeoutMs);
    std::optional<CheckResult> out;
    QObject::connect(&check, &Check::finished, &check,
        [&out](bool ok, bool refused, const QString &words) { out = CheckResult { ok, refused, words }; });
    check.start();
    for (int i = 0; i < 1000 && !out; ++i)
        QTest::qWait(10);
    return out;
}

bool anyFileHolds(const QString &folder, const QByteArray &text)
{
    const QFileInfoList files = QDir(folder).entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QFileInfo &f : files) {
        QFile file(f.absoluteFilePath());
        if (file.open(QIODevice::ReadOnly) && file.readAll().contains(text))
            return true;
    }
    for (const QFileInfo &d : QDir(folder).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
        if (anyFileHolds(d.absoluteFilePath(), text))
            return true;
    return false;
}

}

class RemoteServersTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void aServerIsKeptWithItsKeyInTheKeyStoreOnly();
    void noKeyStoreNothingKept();
    void anAddressPlainHttpOutsideTheTailnetIsRefused();
    void removingForgetsTheKeyToo();
    void theCheckSaysWhatTheServerSaid();

private:
    QTemporaryDir m_dir;
};

void RemoteServersTest::aServerIsKeptWithItsKeyInTheKeyStoreOnly()
{
    QVERIFY(m_dir.isValid());
    const QString ini = m_dir.filePath(QStringLiteral("a/linuxbee.conf"));
    const QString key = QStringLiteral("nds_KeptKey0000000000000000");
    MemoryKeyStore keys;
    ServerEntry added;
    {
        QSettings settings(ini, QSettings::IniFormat);
        ServerList list(&settings, &keys);
        QCOMPARE(list.add(QUrl(QStringLiteral("http://100.101.102.103:4533")), key, &added), QString());
        QCOMPARE(added.key, QStringLiteral("n1"));
        QCOMPARE(added.address, QUrl(QStringLiteral("http://100.101.102.103:4533")));
        QVERIFY(!added.keyringEntry.isEmpty());
        ServerEntry second;
        QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1:4533")), QStringLiteral("nds_Second00000000000000000"), &second),
            QString());
        QCOMPARE(second.key, QStringLiteral("n2"));
        QVERIFY(second.keyringEntry != added.keyringEntry);
        settings.sync();
    }
    // RM-KEYS: the key is in the key store, under the entry's name ...
    QCOMPARE(keys.secrets.value(added.keyringEntry), key);
    // ... and in no file (the settings included).
    QVERIFY(!anyFileHolds(m_dir.filePath(QStringLiteral("a")), key.toUtf8()));
    // A fresh list on the same settings reads both back, the key from the store.
    QSettings settings(ini, QSettings::IniFormat);
    ServerList list(&settings, &keys);
    QCOMPARE(list.servers().size(), 2);
    QCOMPARE(list.servers().first().key, QStringLiteral("n1"));
    QString error;
    const auto server = list.server(QStringLiteral("n1"), &error);
    QVERIFY2(server.has_value(), qPrintable(error));
    QCOMPARE(server->apiKey, key);
    QCOMPARE(server->key, QStringLiteral("n1"));
    QVERIFY(!list.server(QStringLiteral("n9"), &error).has_value());
}

void RemoteServersTest::noKeyStoreNothingKept()
{
    const QString ini = m_dir.filePath(QStringLiteral("b/linuxbee.conf"));
    MemoryKeyStore keys;
    keys.unavailable = QStringLiteral("no keyring is running");
    QSettings settings(ini, QSettings::IniFormat);
    ServerList list(&settings, &keys);
    const QString words = list.add(QUrl(QStringLiteral("http://127.0.0.1:4533")), QStringLiteral("nds_Any000000000000000000000"));
    QVERIFY(!words.isEmpty());
    QVERIFY2(words.contains(QStringLiteral("no keyring is running")), qPrintable(words));
    QVERIFY(list.servers().isEmpty());
    settings.sync();
    QVERIFY(!anyFileHolds(m_dir.filePath(QStringLiteral("b")), "nds_Any"));
    QVERIFY(!anyFileHolds(m_dir.filePath(QStringLiteral("b")), "127.0.0.1"));
}

void RemoteServersTest::anAddressPlainHttpOutsideTheTailnetIsRefused()
{
    MemoryKeyStore keys;
    QSettings settings(m_dir.filePath(QStringLiteral("c/linuxbee.conf")), QSettings::IniFormat);
    ServerList list(&settings, &keys);
    const QString words = list.add(QUrl(QStringLiteral("http://music.example.org:4533")), QStringLiteral("nds_Any000000000000000000000"));
    QVERIFY2(words.contains(QStringLiteral("https")), qPrintable(words));
    QVERIFY(list.servers().isEmpty());
    QVERIFY(keys.secrets.isEmpty());
    QVERIFY(!list.add(QUrl(QStringLiteral("not an address")), QStringLiteral("nds_Any000000000000000000000")).isEmpty());
    QVERIFY(!list.add(QUrl(QStringLiteral("http://127.0.0.1:4533")), QString()).isEmpty()); // no key
    QVERIFY(keys.secrets.isEmpty());
}

void RemoteServersTest::removingForgetsTheKeyToo()
{
    MemoryKeyStore keys;
    QSettings settings(m_dir.filePath(QStringLiteral("d/linuxbee.conf")), QSettings::IniFormat);
    ServerList list(&settings, &keys);
    ServerEntry added;
    QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1:4533")), QStringLiteral("nds_Gone0000000000000000000"), &added), QString());
    QCOMPARE(keys.secrets.size(), 1);
    QCOMPARE(list.remove(added.key), QString());
    QVERIFY(list.servers().isEmpty());
    QVERIFY(keys.secrets.isEmpty());
    QVERIFY(!list.remove(QStringLiteral("n7")).isEmpty());
    // A key is never reused: the next server is n2, not n1 again (a pin or a queue may still name n1).
    ServerEntry next;
    QCOMPARE(list.add(QUrl(QStringLiteral("http://127.0.0.1:4533")), QStringLiteral("nds_Next0000000000000000000"), &next), QString());
    QCOMPARE(next.key, QStringLiteral("n2"));
}

void RemoteServersTest::theCheckSaysWhatTheServerSaid()
{
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    auto r = checkOnce({ QStringLiteral("n1"), fake.url(), fake.key });
    QVERIFY(r.has_value());
    QVERIFY(r->ok);
    QVERIFY(!r->keyRefused);
    QCOMPARE(r->words, QStringLiteral("Navidrome 0.65.0 (fake) answered."));
    QCOMPARE(fake.requestsTo(QStringLiteral("ping")).size(), 1);
    r = checkOnce({ QStringLiteral("n1"), fake.url(), QStringLiteral("nds_Wrong000000000000000000") });
    QVERIFY(r && !r->ok && r->keyRefused);
    QCOMPARE(r->words, QStringLiteral("Navidrome refused the key."));
    fake.delayMs = 3000;
    r = checkOnce({ QStringLiteral("n1"), fake.url(), fake.key }, 300);
    QVERIFY(r && !r->ok && !r->keyRefused);
    QCOMPARE(r->words, QStringLiteral("Navidrome did not answer."));
}

QTEST_MAIN(RemoteServersTest)
#include "tst_remote_servers.moc"
