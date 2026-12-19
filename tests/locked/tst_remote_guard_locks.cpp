// LOCKED ACCEPTANCE TEST (N-3L: RM-GUARD's open items from the N-3 round 2 review). Written by the planner,
// not the builder. The builder makes these pass by changing src/, never by editing this file. A test believed
// to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/remote.md (RM-GUARD, round 2 and N-3L). Each row works in a temporary working
// folder holding a real `navidrome:` folder, the place a file API makes of a claiming text with its `//`
// folded; nothing there may change.
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "library/library.h"
#include "organise/organiser.h"
#include "remote/guard.h"
#include "remote/remote.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// Every file under `root`, with its size, sorted.
QStringList listing(const QString &root)
{
    QStringList out;
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        out.append(path.mid(root.size()) + QLatin1Char(' ') + QString::number(QFileInfo(path).size()));
    }
    out.sort();
    return out;
}

struct InAFolder {
    QTemporaryDir dir;
    QString before = QDir::currentPath();
    InAFolder() { QDir::setCurrent(dir.path()); }
    ~InAFolder() { QDir::setCurrent(before); }
};

}

class RemoteGuardLocksTest : public QObject {
    Q_OBJECT
private slots:
    void openToReadOfAClaimingPathMakesNothing();
    void aLocalTwinOfAClaimingTextIsItsOwnInput();
    void aLeadingByteOrderMarkIsNotPartOfTheText();
};

void RemoteGuardLocksTest::openToReadOfAClaimingPathMakesNothing()
{
    // N-3L, RM-GUARD: Library::openToRead refuses a claiming path as Library::open does, before SQLite is
    // asked: no -shm or -wal beside the real database at the folded place (the review: 31 of 31 made them).
    InAFolder f;
    QVERIFY(QDir(f.dir.path()).mkpath(s(u"navidrome:/k1/sub")));
    const QString real = f.dir.path() + s(u"/navidrome:/k1/sub/lib.db");
    {
        QString error;
        auto made = Library::open(real, &error); // the control: a real library, in WAL mode
        QVERIFY2(made, qPrintable(error));
    }
    const QStringList before = listing(f.dir.path());
    QVERIFY(before.contains(s(u"/navidrome:/k1/sub/lib.db ")
        + QString::number(QFileInfo(real).size())));
    for (const QString &path : { s(u"navidrome://k1/sub/lib.db"), s(u"NAVIDROME://k1/sub/lib.db"),
             s(u"navidrome:/k1/sub/lib.db"), s(u"navidrome%3A//k1/sub/lib.db") }) {
        QString error;
        auto opened = Library::openToRead(path, &error);
        QVERIFY2(!opened, qPrintable(path));
        QCOMPARE(error, remote::guardWords());
        QCOMPARE(listing(f.dir.path()), before);
    }
}

void RemoteGuardLocksTest::aLocalTwinOfAClaimingTextIsItsOwnInput()
{
    // N-3L, RM-GUARD (the review's C7b): planOrganise tells inputs apart by a key that keeps a claiming text
    // as given. A local file whose cleaned path equals a claiming text's folded form is its own input, and
    // is organised.
    InAFolder f;
    QVERIFY(QDir(f.dir.path()).mkpath(s(u"NAVIDROME:/k1/song")));
    const QString local = f.dir.path() + s(u"/NAVIDROME:/k1/song/x.flac");
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.flac"), local));
    OrganiseOptions options;
    options.targetRoot = f.dir.path() + s(u"/out");
    options.useTemplate = false;
    const QList<PlannedMove> plan = planOrganise({ s(u"NAVIDROME://k1/song/x.flac"), local }, options);
    QCOMPARE(plan.size(), 2);
    QVERIFY(plan.value(0).remote);
    QCOMPARE(plan.value(1).source, local);
    QCOMPARE(int(plan.value(1).status), int(PlannedMove::Status::Ready));
    QCOMPARE(plan.value(1).target, f.dir.path() + s(u"/out/x.flac"));
}

void RemoteGuardLocksTest::aLeadingByteOrderMarkIsNotPartOfTheText()
{
    // N-3L, RM-GUARD: a leading U+FEFF is not part of the text. What follows it decides: a claiming text
    // still claims remote; an absolute local path is still local. The mark is put in as a QChar: Qt's
    // fromUtf16 and fromUtf8 drop one leading mark, so a string literal would not hold it.
    const QString bom(QChar(0xFEFF));
    QCOMPARE(bom.size(), 1);
    QVERIFY((bom + s(u"navidrome://k1/song/s1")).startsWith(QChar(0xFEFF))); // the mark is there
    QVERIFY(remote::claimsRemote(bom + s(u"navidrome://k1/song/s1")));
    QVERIFY(remote::claimsRemote(bom + s(u"NAVIDROME:/k1/song/s1")));
    QVERIFY(remote::claimsRemote(bom + bom + s(u"navidrome://k1/song/s1")));
    QVERIFY(remote::claimsRemote(bom + s(u"navidrome%3A//k1/song/s1")));
    QVERIFY(!remote::claimsRemote(bom + s(u"/music/someone/navidrome:/x.flac")));
    QVERIFY(!remote::claimsRemote(s(u"/music/someone/") + bom + s(u"navidrome:/x.flac")));
    // And so through a guard: the library refuses to open it, and makes nothing.
    InAFolder f;
    QString error;
    QVERIFY(!Library::open(bom + s(u"navidrome://k1/lib.db"), &error));
    QCOMPARE(error, remote::guardWords());
    QCOMPARE(listing(f.dir.path()), QStringList());
}

QTEST_MAIN(RemoteGuardLocksTest)
#include "tst_remote_guard_locks.moc"
