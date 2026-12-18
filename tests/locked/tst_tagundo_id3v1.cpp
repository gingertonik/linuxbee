// LOCKED ACCEPTANCE TEST (ID3V1-PREF: the step's writes follow the setting; Undo gives back the ID3v1 tag
// the file had, or none). Written by the planner, not the builder. The builder makes these pass by changing
// src/, never by editing this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-writing.md (W-ID3V1, W-ID3V1-PREF), docs/spec/tag-undo.md (UN-ID3V1).
// Fixtures: tags/basic.mp3 has no ID3v1 tag; tags/only23.mp3 has one.
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagundo/tagundo.h"

using namespace linuxbee;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// The last 128 bytes begin "TAG": an ID3v1 tag, read from the bytes and not from the reader.
bool trailer(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() < 128)
        return false;
    f.seek(f.size() - 128);
    return f.read(3) == "TAG";
}

TagChanges title(const QString &value)
{
    TagChanges change;
    change.fields.insert(s(u"Title"), { value });
    return change;
}

}

class TagUndoId3v1Test : public QObject {
    Q_OBJECT
private slots:
    void init();
    void onIsTheDefault();
    void offAddsNoneToAFileWithNone();
    void offRemovesAnExistingOne();
    void undoGivesBackNoneWhenTheFileHadNone_data();
    void undoGivesBackNoneWhenTheFileHadNone();
    void undoGivesBackTheOneTheFileHad();
    void aWriteOutsideAStepFollowsTheSetting();

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString put(const char *from, const char *to);
};

void TagUndoId3v1Test::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
}

QString TagUndoId3v1Test::put(const char *from, const char *to)
{
    const QString target = m_dir->filePath(QLatin1String(to));
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA) + QStringLiteral("/tags/") + QLatin1String(from), target))
        return QString();
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

void TagUndoId3v1Test::onIsTheDefault()
{
    // W-ID3V1 as before: with nothing set, a save adds an ID3v1 tag to a file that had none.
    const QString f = put("basic.mp3", "a.mp3");
    QVERIFY(!trailer(f));
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.begin(s(u"Edit Tags"));
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(trailer(f));
}

void TagUndoId3v1Test::offAddsNoneToAFileWithNone()
{
    const QString f = put("basic.mp3", "a.mp3");
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.setWriteId3v1(false);
    undo.begin(s(u"Edit Tags"));
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY2(!trailer(f), "the save added an ID3v1 tag with the setting off");
    QCOMPARE(readTags(f).tags.first(s(u"Title")), s(u"New"));
}

void TagUndoId3v1Test::offRemovesAnExistingOne()
{
    const QString f = put("only23.mp3", "b.mp3");
    QVERIFY(trailer(f));
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.setWriteId3v1(false);
    undo.begin(s(u"Edit Tags"));
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(!trailer(f));
    QVERIFY(!readTags(f).tags.tagTypes.contains(s(u"ID3v1")));
}

void TagUndoId3v1Test::undoGivesBackNoneWhenTheFileHadNone_data()
{
    QTest::addColumn<bool>("on");
    QTest::newRow("the setting off") << false;
    QTest::newRow("the setting on: the save added one") << true;
}

void TagUndoId3v1Test::undoGivesBackNoneWhenTheFileHadNone()
{
    QFETCH(bool, on);
    const QString f = put("basic.mp3", "a.mp3");
    const QString was = readTags(f).tags.first(s(u"Title"));
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.setWriteId3v1(on);
    undo.begin(s(u"Edit Tags"));
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(trailer(f), on);
    const TagUndo::Outcome outcome = undo.undo();
    QCOMPARE(outcome.restored, QStringList({ f }));
    QVERIFY2(!trailer(f), "Undo left an ID3v1 tag on a file that had none");
    QCOMPARE(readTags(f).tags.first(s(u"Title")), was);
}

void TagUndoId3v1Test::undoGivesBackTheOneTheFileHad()
{
    // The setting off removed it; Undo puts one back, holding the values put back. The setting is
    // still off at the Undo: the put-back does not follow it.
    const QString f = put("only23.mp3", "b.mp3");
    const QString was = readTags(f).tags.first(s(u"Title"));
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.setWriteId3v1(false);
    undo.begin(s(u"Edit Tags"));
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok));
    undo.end();
    QVERIFY(!trailer(f));
    QCOMPARE(undo.undo().restored, QStringList({ f }));
    QVERIFY2(trailer(f), "Undo did not give back the ID3v1 tag the file had");
    QVERIFY(readTags(f).tags.tagTypes.contains(s(u"ID3v1")));
    QCOMPARE(readTags(f).tags.first(s(u"Title")), was);
}

void TagUndoId3v1Test::aWriteOutsideAStepFollowsTheSetting()
{
    const QString f = put("basic.mp3", "a.mp3");
    TagUndo undo(m_dir->filePath(s(u"scratch")));
    undo.setWriteId3v1(false);
    QCOMPARE(int(undo.write(f, title(s(u"New"))).status), int(WriteResult::Status::Ok)); // no step open
    QVERIFY(!trailer(f));
}

QTEST_MAIN(TagUndoId3v1Test)
#include "tst_tagundo_id3v1.moc"
