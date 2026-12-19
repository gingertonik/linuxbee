// LOCKED ACCEPTANCE TEST (N2L: the N-2 round 2 review's lock gaps, the key in the path, and the words).
// Written by the planner, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-SAVE, RM-CHECK, RM-PAGE; N2L). Every request goes to the fake
// server in this process; LINUXBEE_REMOTE_ONLY is 127.0.0.1.
#include <QFile>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

#include "preferences/navidromepage.h"
#include "support/fakesubsonic.h"

using namespace linuxbee;
using linuxbee::test::FakeSubsonic;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// Refuses every write, or every removal, as a locked keyring whose prompt was cancelled does. Its words
// have no full stop of their own, as QtKeychain's often do not.
class RefusingStore : public remote::MemoryKeyStore {
public:
    bool refuseWrites = true;
    bool refuseRemovals = false;
    bool write(const QString &entry, const QString &secret, QString *error) override
    {
        if (!refuseWrites)
            return MemoryKeyStore::write(entry, secret, error);
        if (error)
            *error = QStringLiteral("the keyring stayed locked");
        return false;
    }
    bool remove(const QString &entry, QString *error) override
    {
        if (!refuseRemovals)
            return MemoryKeyStore::remove(entry, error);
        if (error)
            *error = QStringLiteral("the keyring stayed locked");
        return false;
    }
};

bool fileHolds(const QString &path, const QByteArray &text)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) && f.readAll().contains(text);
}

struct Rig {
    QTemporaryDir dir;
    QSettings settings { dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat };
    ui::NavidromePage page;
    explicit Rig(remote::KeyStore *store)
        : page(&settings, store)
    {
    }
    QListWidget *servers() { return page.findChild<QListWidget *>(QStringLiteral("servers")); }
    QLabel *status() { return page.findChild<QLabel *>(QStringLiteral("status")); }
    QLineEdit *apiKey() { return page.findChild<QLineEdit *>(QStringLiteral("apiKey")); }
    void typeIn(const QString &a, const QString &k)
    {
        page.findChild<QLineEdit *>(QStringLiteral("address"))->setText(a);
        apiKey()->setText(k);
        page.findChild<QPushButton *>(QStringLiteral("add"))->click();
    }
};

quint16 aClosedPort()
{
    QTcpServer closed;
    if (!closed.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = closed.serverPort();
    closed.close();
    return port;
}

}

class NavidromePageN2LTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("LINUXBEE_REMOTE_ONLY", "127.0.0.1"); }
    void anUnreadableAnswerIsNotKept();
    void aRefusedTakeBackIsSaidAsSuch();
    void anEmptyUserNameIsRefused();
    void aKeyInThePathIsRefused();
    void theStoresWordsAreASentence();
};

void NavidromePageN2LTest::anUnreadableAnswerIsNotKept()
{
    // RM-CHECK round 2 (the review's R1): a 2xx answer linuxBee cannot read is not "did not answer", and
    // RM-PAGE keeps nothing for it.
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.reshape = [](const QString &, QJsonObject *body) { body->insert(QStringLiteral("status"), QStringLiteral("maybe")); };
    remote::Check check({ QStringLiteral("n1"), fake.url(), fake.key });
    std::optional<std::pair<bool, QString>> out;
    QObject::connect(&check, &remote::Check::finished, &check,
        [&out](bool ok, bool, const QString &words) { out = std::make_pair(ok, words); });
    check.start();
    QTRY_VERIFY_WITH_TIMEOUT(out.has_value(), 10000);
    QVERIFY(!out->first);
    QVERIFY(!check.unreachable());
    QCOMPARE(out->second, s(u"Navidrome gave an answer linuxBee could not read."));
    remote::MemoryKeyStore keys;
    Rig r(&keys);
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(s(u"Nothing was kept")), 10000);
    QCOMPARE(r.servers()->count(), 0);
    QVERIFY(keys.secrets.isEmpty());
}

void NavidromePageN2LTest::aRefusedTakeBackIsSaidAsSuch()
{
    // RM-PAGE round 2 (the review's R2): the key refused, and the store refuses the take-back. The server
    // stays listed, and the line says so; it never says "Nothing was kept".
    RefusingStore keys;
    keys.refuseWrites = false;
    keys.refuseRemovals = true;
    Rig r(&keys);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    fake.authError = 44;
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(s(u"taken back out")), 10000);
    QCOMPARE(r.status()->text(),
        s(u"Navidrome refused the key. The server could not be taken back out: The key could not be removed: "
          u"the keyring stayed locked."));
    QCOMPARE(r.servers()->count(), 1);
    QCOMPARE(keys.secrets.size(), 1);
}

void NavidromePageN2LTest::anEmptyUserNameIsRefused()
{
    // RM-SAVE round 2 (the review's R3): an `@` in the authority is refused, with nothing before it too.
    QTemporaryDir dir;
    QSettings settings(dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerList list(&settings, &keys);
    for (const char *a : { "http://@127.0.0.1:4533", "http://:@127.0.0.1:4533", "HTTP://@127.0.0.1:4533/music" })
        QVERIFY2(!list.add(QUrl(QString::fromLatin1(a)), s(u"nds_Any000000000000000000000")).isEmpty(), a);
    QVERIFY(list.servers().isEmpty());
    QVERIFY(keys.secrets.isEmpty());
}

void NavidromePageN2LTest::aKeyInThePathIsRefused()
{
    // RM-SAVE (N2L): a path holds only letters, digits and - . _ ~ between its slashes, and never the API
    // key. The review: against a server that cannot be reached, `http://host/KEY` was kept with the key in
    // the settings and the list.
    const QString key = s(u"nds_InThePath00000000000000");
    QTemporaryDir dir;
    QSettings settings(dir.filePath(QStringLiteral("linuxbee.conf")), QSettings::IniFormat);
    remote::MemoryKeyStore keys;
    remote::ServerList list(&settings, &keys);
    for (const QString &path : { QString(u'/' + key), s(u"/music/") + key.toLower(), s(u"/x;apiKey=") + key,
             s(u"/%3FapiKey=") + key, s(u"/a%20b"), s(u"/a,b") }) {
        const QString words = list.add(QUrl(s(u"http://127.0.0.1:4533") + path), key);
        QVERIFY2(!words.isEmpty(), qPrintable(path));
        QVERIFY2(!words.contains(key, Qt::CaseInsensitive), qPrintable(words));
    }
    QVERIFY(list.servers().isEmpty());
    QVERIFY(keys.secrets.isEmpty());
    // A proxy's prefix is still an address.
    for (const char *a : { "http://127.0.0.1:4533/navidrome", "http://127.0.0.1:4533/music/nav-1.0_x~y" })
        QCOMPARE(list.add(QUrl(QString::fromLatin1(a)), key), QString());
    // Through the page, a server that cannot be reached: nothing kept, the key in no file.
    remote::MemoryKeyStore pageKeys;
    Rig r(&pageKeys);
    const quint16 port = aClosedPort();
    QVERIFY(port != 0);
    r.typeIn(s(u"http://127.0.0.1:%1/").arg(port) + key, key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(s(u"Nothing was kept")), 10000);
    QCOMPARE(r.servers()->count(), 0);
    r.settings.sync();
    QVERIFY(!fileHolds(r.settings.fileName(), key.toUtf8()));
}

void NavidromePageN2LTest::theStoresWordsAreASentence()
{
    // RM-PAGE (N2L): the key store's own words are shown as it gives them, ended by a full stop, before the
    // page's own.
    RefusingStore keys;
    Rig r(&keys);
    FakeSubsonic fake;
    QVERIFY(fake.listen());
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(s(u"Nothing was kept")), 10000);
    QCOMPARE(r.status()->text(), s(u"The key could not be kept: the keyring stayed locked. Nothing was kept."));
    keys.refuseWrites = false;
    r.typeIn(fake.url().toString(), fake.key);
    QTRY_COMPARE_WITH_TIMEOUT(r.servers()->count(), 1, 10000);
    keys.refuseRemovals = true;
    r.servers()->setCurrentRow(0);
    r.page.findChild<QPushButton *>(QStringLiteral("remove"))->click();
    QTRY_VERIFY_WITH_TIMEOUT(r.status()->text().contains(s(u"Nothing was removed")), 10000);
    QCOMPARE(r.status()->text(), s(u"The key could not be removed: the keyring stayed locked. Nothing was removed."));
}

QTEST_MAIN(NavidromePageN2LTest)
#include "tst_ui_navidromepage_n2l.moc"
