// LOCKED ACCEPTANCE TEST (tag undo: the list of kept covers). Written by the reviewer, not the
// builder. The builder makes these pass by changing src/, never by editing this file. A test
// believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md, UN-RECORD step 5, "the list" (`setList`). The write-path
// audit of undo (2026-11-18, A5): a run killed in the middle of a step, or of its undo, left covers
// that had been taken out of the files only in the scratch folder, with no record of which file
// each belonged to; the next start deleted them. The list names them, and is on the disk before a
// file loses them.
//
// Every case works in a temporary folder, on copies of fixtures.
#include <QtTest>

#include <QJsonDocument>
#include <QJsonObject>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using linuxbee::Picture;
using linuxbee::TagChanges;
using linuxbee::TagUndo;
using linuxbee::WriteResult;

namespace {

TagChanges noPictures()
{
    TagChanges change;
    change.pictures = QList<Picture>();
    return change;
}

int pictureCount(const QString &path)
{
    return int(linuxbee::readTags(path).tags.pictures.size());
}

// Every line of the list, each a JSON object; a line that is not one is an empty object.
QList<QJsonObject> lines(const QString &list)
{
    QList<QJsonObject> out;
    QFile file(list);
    if (!file.open(QIODevice::ReadOnly))
        return out;
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (line.isEmpty())
            continue;
        out.append(QJsonDocument::fromJson(line).object());
    }
    return out;
}

} // namespace

class TagUndoKeptListTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void theListIsOnTheDiskBeforeTheFileLosesItsCovers();
    void aChangeThatKeepsNoPictureWritesNoLine();
    void aFilePutBackIsMarkedRestored();
    void aPathOfAnyShapeIsWrittenWhole();
    void noListMeansNoChange();
    void withNoListSetNoneIsWritten();

private:
    QString copy(const char *fixture, const QString &as);
    QTemporaryDir m_dir;
    QString m_work;
    QString m_scratch;
    QString m_list;
    int m_counter = 0;
};

void TagUndoKeptListTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    m_scratch = m_work + QStringLiteral("/scratch");
    m_list
        = m_work + QStringLiteral("/kept.jsonl"); // beside the scratch folder, as the shell has it
    QVERIFY(QDir().mkpath(m_work));
}

QString TagUndoKeptListTest::copy(const char *fixture, const QString &as)
{
    const QString target = m_work + QLatin1Char('/') + as;
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// UN-RECORD step 5, the list: when the writer is called, the list already has one line for each
// picture kept for the file: its path, the picture's file in the scratch folder (which is there),
// its type, MIME type and description.
void TagUndoKeptListTest::theListIsOnTheDiskBeforeTheFileLosesItsCovers()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QCOMPARE(pictureCount(file), 1); // GEN: basic.m4a has one
    const Picture before = linuxbee::readTags(file).tags.pictures.first();
    QList<QJsonObject> seen;
    bool called = false;
    const TagUndo::Writer watch = [&](const QString &path, const TagChanges &changes) {
        called = true;
        seen = lines(m_list);
        return linuxbee::writeTags(path, changes);
    };
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures(), watch).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(called);
    QCOMPARE(seen.size(), 1);
    const QJsonObject line = seen.first();
    QCOMPARE(line.value(QStringLiteral("path")).toString(), file);
    const QString picture = line.value(QStringLiteral("picture")).toString();
    QVERIFY2(picture.endsWith(QStringLiteral(".picture")), qPrintable(picture));
    QVERIFY(QFileInfo::exists(m_scratch + QLatin1Char('/') + picture));
    QCOMPARE(line.value(QStringLiteral("type")).toString(), before.type);
    QCOMPARE(line.value(QStringLiteral("mime")).toString(), before.mimeType);
    QCOMPARE(line.value(QStringLiteral("description")).toString(), before.description);
    QCOMPARE(pictureCount(file), 0);
}

// UN-RECORD step 5: a change that does not name the pictures keeps none, and writes no line.
void TagUndoKeptListTest::aChangeThatKeepsNoPictureWritesNoLine()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Edit Tags"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Album"), { QStringLiteral("Other") });
    QCOMPARE(int(undo.write(file, change).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(lines(m_list).size(), 0);
}

// UN-RECORD step 5: a file Undo puts back gets a line `restored`, with its path, after the lines it
// had. A file that is not put back gets none.
void TagUndoKeptListTest::aFilePutBackIsMarkedRestored()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    const QString other = copy("basic.flac", QStringLiteral("a.flac"));
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures()).status), int(WriteResult::Status::Ok));
    QCOMPARE(int(undo.write(other, noPictures()).status), int(WriteResult::Status::Ok));
    undo.end();
    // The second file is no longer the file that was edited (UN-SAME): it is not put back.
    {
        QFile f(other);
        QVERIFY(f.open(QIODevice::Append));
        QVERIFY(f.write("x") == 1);
    }
    const TagUndo::Outcome outcome = undo.undo();
    QCOMPARE(outcome.restored, QStringList({ file }));
    const QList<QJsonObject> all = lines(m_list);
    QStringList restored;
    for (const QJsonObject &line : all) {
        if (line.contains(QStringLiteral("restored")))
            restored.append(line.value(QStringLiteral("restored")).toString());
    }
    QCOMPARE(restored, QStringList({ file }));
    QVERIFY(!all.isEmpty() && all.last().contains(QStringLiteral("restored")));
}

// UN-RECORD step 5: one JSON object a line, so a path with a tab, a quote or a line break in it is
// written whole and read back the same.
void TagUndoKeptListTest::aPathOfAnyShapeIsWrittenWhole()
{
    const QString file = copy("basic.m4a", QStringLiteral("a\ttab \"quoted\"\nnext.m4a"));
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(undo.write(file, noPictures()).status), int(WriteResult::Status::Ok));
    undo.end();
    const QList<QJsonObject> all = lines(m_list);
    QCOMPARE(all.size(), 1);
    QCOMPARE(all.first().value(QStringLiteral("path")).toString(), file);
}

// UN-RECORD: a list that cannot be written is a picture that cannot be kept: the result is Failed
// with `the earlier pictures could not be kept`, the writer is not called, and the file keeps its
// cover.
void TagUndoKeptListTest::noListMeansNoChange()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    QVERIFY(QDir().mkpath(m_list)); // a folder where the list goes: it cannot be written
    bool called = false;
    const TagUndo::Writer watch = [&](const QString &path, const TagChanges &changes) {
        called = true;
        return linuxbee::writeTags(path, changes);
    };
    TagUndo undo(m_scratch);
    undo.setList(m_list);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult result = undo.write(file, noPictures(), watch);
    undo.end();
    QCOMPARE(int(result.status), int(WriteResult::Status::Failed));
    QCOMPARE(
        result.problems, QStringList({ QStringLiteral("the earlier pictures could not be kept") }));
    QVERIFY(!called);
    QCOMPARE(pictureCount(file), 1);
    QVERIFY(!undo.canUndo());
}

// UN-RECORD step 5: an undo given no list writes none, and the scratch folder holds pictures alone.
void TagUndoKeptListTest::withNoListSetNoneIsWritten()
{
    const QString file = copy("basic.m4a", QStringLiteral("b.m4a"));
    TagUndo plain(m_scratch);
    plain.begin(QStringLiteral("Remove Tags"));
    QCOMPARE(int(plain.write(file, noPictures()).status), int(WriteResult::Status::Ok));
    plain.end();
    QVERIFY(!QFileInfo::exists(m_list));
    const QStringList files = QDir(m_scratch).entryList(QDir::Files | QDir::Hidden);
    QCOMPARE(files.size(), 1);
    QVERIFY(files.first().endsWith(QStringLiteral(".picture")));
}

QTEST_GUILESS_MAIN(TagUndoKeptListTest)
#include "tst_tagundo_keptlist.moc"
