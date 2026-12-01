// LOCKED ACCEPTANCE TEST (tag writing: three kinds of `other` key are refused, to remove as to give
// values, whether or not the change is Undo's). Written by the planner from the A3 reviewer's probe
// rows, not by the builder. The builder makes these pass by changing src/, never by editing this
// file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md, W-INVALID. A Vorbis `METADATA_BLOCK_PICTURE` (in any
// letters) is the pictures, written only through `pictures`; an empty key and a key holding `=`
// cannot be stored. The A3 review (2026-12-01, B3 to B5) found these refusals held only by its
// probe: a fault that let any of them through passed every locked test. fix-81 widens what a
// removal may name; these rows are what it must not widen.
//
// Every case works on a copy of a fixture in a temporary folder.
#include <QtTest>

#include "tags/tagwriter.h"

using linuxbee::TagChanges;
using linuxbee::WriteResult;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

} // namespace

class TagWriteRefusedKeysTest : public QObject {
    Q_OBJECT
private slots:
    void refusedEitherWay_data();
    void refusedEitherWay();

private:
    QTemporaryDir m_dir;
    int m_counter = 0;
};

void TagWriteRefusedKeysTest::refusedEitherWay_data()
{
    QTest::addColumn<QString>("file");
    QTest::addColumn<QString>("key");
    QTest::addColumn<bool>("putBack");
    QTest::addColumn<bool>("values");
    for (const bool pb : { false, true }) {
        for (const bool v : { false, true }) {
            const QString tag = QStringLiteral(" putBack=%1 values=%2").arg(pb).arg(v);
            const auto row = [&](const char *name, const char *file, const QString &key) {
                QTest::newRow(qPrintable(QLatin1String(name) + tag)) << QString::fromLatin1(file) << key << pb << v;
            };
            row("flac METADATA_BLOCK_PICTURE", "twohomes.flac", QStringLiteral("METADATA_BLOCK_PICTURE"));
            row("flac metadata_block_picture", "twohomes.flac", QStringLiteral("metadata_block_picture"));
            row("flac empty key", "twohomes.flac", QString());
            row("flac A=B", "twohomes.flac", QStringLiteral("A=B"));
            row("mp3 A=B", "twohomes.mp3", QStringLiteral("A=B"));
            row("m4a empty key", "twohomes.m4a", QString());
        }
    }
}

// W-INVALID: the change is refused, with InvalidChange, and the file's bytes are as they were.
void TagWriteRefusedKeysTest::refusedEitherWay()
{
    QFETCH(QString, file);
    QFETCH(QString, key);
    QFETCH(bool, putBack);
    QFETCH(bool, values);
    QVERIFY(m_dir.isValid());
    const QString path = m_dir.filePath(QStringLiteral("%1-%2").arg(++m_counter).arg(file));
    QVERIFY(QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + file, path));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    const QByteArray before = bytesOf(path);
    TagChanges change;
    change.putBack = putBack;
    change.other.insert(key, values ? QStringList { QStringLiteral("x") } : QStringList());
    const WriteResult result = linuxbee::writeTags(path, change);
    QCOMPARE(int(result.status), int(WriteResult::Status::InvalidChange));
    QVERIFY(!result.problems.isEmpty());
    QVERIFY(bytesOf(path) == before);
}

QTEST_GUILESS_MAIN(TagWriteRefusedKeysTest)
#include "tst_tagwrite_refused_keys.moc"
