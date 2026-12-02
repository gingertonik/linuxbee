// LOCKED ACCEPTANCE TEST (tag undo and Remove Tags: a field stored under two of its names). Written
// by the reviewer, not the builder. The builder makes these pass by changing src/, never by editing
// this file. A test believed to be wrong is reported, with the reason, and left alone.
//
// Expected values: docs/spec/tag-undo.md (UN-RECORD, the second names; UN-PUTBACK) and
// docs/spec/tag-writing.md (W-INVALID, a removal; W-PUTBACK). The write-path audit of undo
// (2026-11-18, A3) found that an edit of Publisher then Undo lost a TXXX:PUBLISHER frame for good;
// the audit of the tags (2026-11-17) and of undo (C1) found Remove Tags with "All tags" refused on
// every file that holds a field under two names. The two are one key: the reader shows the second
// name as an `other` key (R-OTHER), a save of the field takes it out (W-ONEHOME), and W-INVALID
// refused both its removal and its return. Undo may give it back (UN-PUTBACK), and since fix-81
// (2026-12-01, after Undo gives back the file's own entries, UN-RAW) a plain change may take it
// out, so Remove Tags with "All tags" works on such a file and Undo gives everything back.
//
// The fixtures twohomes.mp3, .flac, .m4a and twohomes-org.flac are made by
// tests/data/tags/make_twohomes.py (mutagen) and committed. Every case works on copies in a
// temporary folder.
#include <QtTest>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/tagtools.h"
#include "tagundo/tagundo.h"

using linuxbee::ReadResult;
using linuxbee::RemoveOptions;
using linuxbee::TagChanges;
using linuxbee::TagUndo;
using linuxbee::TrackTags;
using linuxbee::WriteResult;

namespace {

QString s(const char16_t *text)
{
    return QString::fromUtf16(text);
}

// What a file says, without pictures: its fields and its other keys.
struct Said {
    QMap<QString, QStringList> fields;
    QMap<QString, QStringList> other;
    bool read = false;
};

Said said(const QString &path)
{
    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    const ReadResult result = linuxbee::readTags(path, options);
    Said out;
    out.read = result.status == ReadResult::Status::Ok;
    out.fields = result.tags.fields;
    out.other = result.tags.other;
    return out;
}

QString shown(const QMap<QString, QStringList> &map)
{
    QStringList lines;
    for (auto it = map.cbegin(); it != map.cend(); ++it)
        lines.append(it.key() + QLatin1Char('=') + it.value().join(QLatin1Char('|')));
    return lines.join(QStringLiteral("; "));
}

QByteArray bytesOf(const QString &path)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly))
        return { };
    return in.readAll();
}

} // namespace

class TagUndoSecondNamesTest : public QObject {
    Q_OBJECT
private slots:
    void init();
    void theFixturesHoldTheSecondNames_data();
    void theFixturesHoldTheSecondNames();
    void anEditThenUndoBringsBackBothNames_data();
    void anEditThenUndoBringsBackBothNames();
    void anEditOfTwoFieldsThenUndoBringsBackTheSecondNamesOfBoth();
    void removeAllThenUndoBringsBackEverything_data();
    void removeAllThenUndoBringsBackEverything();
    void aSecondNameIsTakenOutByAPlainChange_data();
    void aSecondNameIsTakenOutByAPlainChange();
    void aPutBackMayTakeOutASecondName();
    void aSecondNameIsNotGivenAValueByAPlainChange();
    void theUndoMarksItsChangesPutBack();
    void aPutBackNeverWritesTheFieldOverItsSecondName();

private:
    QString copy(const char *fixture);
    QTemporaryDir m_dir;
    QString m_work;
    QString m_scratch;
    int m_counter = 0;
};

void TagUndoSecondNamesTest::init()
{
    QVERIFY(m_dir.isValid());
    m_work = m_dir.filePath(QStringLiteral("t%1").arg(++m_counter));
    m_scratch = m_work + QStringLiteral("/scratch");
    QVERIFY(QDir().mkpath(m_work));
}

QString TagUndoSecondNamesTest::copy(const char *fixture)
{
    const QString target = m_work + QLatin1Char('/') + QLatin1String(fixture);
    if (!QFile::copy(QStringLiteral(LINUXBEE_TEST_DATA "/tags/") + QLatin1String(fixture), target))
        QTest::qFail("could not copy a fixture", __FILE__, __LINE__);
    QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
    return target;
}

// The rig: each fixture is read as R-OTHER says, the second name in `other`. If this row fails,
// the rows after it test nothing.
void TagUndoSecondNamesTest::theFixturesHoldTheSecondNames_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("field");
    QTest::addColumn<QString>("value");
    QTest::addColumn<QString>("key");
    QTest::addColumn<QString>("second");
    QTest::newRow("mp3 Publisher") << QStringLiteral("twohomes.mp3") << QStringLiteral("Publisher")
                                   << QStringLiteral("First Label") << QStringLiteral("PUBLISHER")
                                   << QStringLiteral("Second Label");
    QTest::newRow("mp3 Grouping") << QStringLiteral("twohomes.mp3") << QStringLiteral("Grouping")
                                  << QStringLiteral("First Grouping") << QStringLiteral("GROUPING")
                                  << QStringLiteral("Second Grouping");
    QTest::newRow("flac Publisher")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Publisher")
        << QStringLiteral("First Label") << QStringLiteral("PUBLISHER")
        << QStringLiteral("Second Label");
    QTest::newRow("flac Year") << QStringLiteral("twohomes.flac") << QStringLiteral("Year")
                               << QStringLiteral("2001") << QStringLiteral("YEAR")
                               << QStringLiteral("1999");
    QTest::newRow("flac Track Count")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Track Count") << QStringLiteral("12")
        << QStringLiteral("TOTALTRACKS") << QStringLiteral("13");
    QTest::newRow("flac Disc Count")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Disc Count") << QStringLiteral("2")
        << QStringLiteral("TOTALDISCS") << QStringLiteral("4");
    QTest::newRow("m4a Publisher") << QStringLiteral("twohomes.m4a") << QStringLiteral("Publisher")
                                   << QStringLiteral("First Label") << QStringLiteral("PUBLISHER")
                                   << QStringLiteral("Second Label");
    QTest::newRow("m4a Year") << QStringLiteral("twohomes.m4a") << QStringLiteral("Year")
                              << QStringLiteral("2001") << QStringLiteral("YEAR")
                              << QStringLiteral("1999");
    QTest::newRow("org.flac Publisher")
        << QStringLiteral("twohomes-org.flac") << QStringLiteral("Publisher")
        << QStringLiteral("First Label") << QStringLiteral("ORGANIZATION")
        << QStringLiteral("Second Label");
}

void TagUndoSecondNamesTest::theFixturesHoldTheSecondNames()
{
    QFETCH(QString, fixture);
    QFETCH(QString, field);
    QFETCH(QString, value);
    QFETCH(QString, key);
    QFETCH(QString, second);
    const Said now = said(copy(fixture.toUtf8().constData()));
    QVERIFY(now.read);
    QCOMPARE(now.fields.value(field), QStringList({ value }));
    QCOMPARE(now.other.value(key), QStringList({ second }));
}

// UN-RECORD, the second names: a change of a field keeps, beside the field, every other key the
// file had that the field is read from, and Undo brings each back. With the number fields, a change
// of Track# keeps the second names of Track Count too (W-NUMBERS: they travel together). What the
// file says after the Undo is what it said before, fields and other keys alike.
void TagUndoSecondNamesTest::anEditThenUndoBringsBackBothNames_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("field");
    QTest::addColumn<QString>("value");
    QTest::newRow("mp3 Publisher (the audit's A3)")
        << QStringLiteral("twohomes.mp3") << QStringLiteral("Publisher")
        << QStringLiteral("Edited");
    QTest::newRow("mp3 Grouping") << QStringLiteral("twohomes.mp3") << QStringLiteral("Grouping")
                                  << QStringLiteral("Edited");
    QTest::newRow("flac Publisher") << QStringLiteral("twohomes.flac")
                                    << QStringLiteral("Publisher") << QStringLiteral("Edited");
    QTest::newRow("flac Year") << QStringLiteral("twohomes.flac") << QStringLiteral("Year")
                               << QStringLiteral("1987");
    QTest::newRow("flac Track Count")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Track Count") << QStringLiteral("20");
    QTest::newRow("flac Track# (its count's second name)")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Track#") << QStringLiteral("7");
    QTest::newRow("flac Disc Count")
        << QStringLiteral("twohomes.flac") << QStringLiteral("Disc Count") << QStringLiteral("9");
    QTest::newRow("m4a Publisher") << QStringLiteral("twohomes.m4a") << QStringLiteral("Publisher")
                                   << QStringLiteral("Edited");
    QTest::newRow("m4a Year") << QStringLiteral("twohomes.m4a") << QStringLiteral("Year")
                              << QStringLiteral("1987");
    QTest::newRow("org.flac Publisher") << QStringLiteral("twohomes-org.flac")
                                        << QStringLiteral("Publisher") << QStringLiteral("Edited");
}

void TagUndoSecondNamesTest::anEditThenUndoBringsBackBothNames()
{
    QFETCH(QString, fixture);
    QFETCH(QString, field);
    QFETCH(QString, value);
    const QString file = copy(fixture.toUtf8().constData());
    const Said before = said(file);
    QVERIFY(before.read);

    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Edit Tags"));
    TagChanges change;
    change.fields.insert(field, { value });
    const WriteResult wrote = undo.write(file, change);
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));
    QCOMPARE(said(file).fields.value(field), QStringList({ value }));

    const TagUndo::Outcome outcome = undo.undo();
    QCOMPARE(outcome.restored, QStringList({ file }));
    QVERIFY2(outcome.failed.isEmpty(), qPrintable(outcome.failed.join(QLatin1Char(' '))));
    const Said after = said(file);
    QCOMPARE(shown(after.fields), shown(before.fields));
    QCOMPARE(shown(after.other), shown(before.other));
}

// UN-RECORD, the second names: every field the change names, not only the first. Publisher and
// Year in one change each keep their own second name, and Undo gives both back.
void TagUndoSecondNamesTest::anEditOfTwoFieldsThenUndoBringsBackTheSecondNamesOfBoth()
{
    const QString file = copy("twohomes.flac");
    const Said before = said(file);
    QVERIFY(before.read);
    QCOMPARE(before.other.value(QStringLiteral("PUBLISHER")), QStringList({ s(u"Second Label") }));
    QCOMPARE(before.other.value(QStringLiteral("YEAR")), QStringList({ s(u"1999") }));

    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Edit Tags"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Publisher"), { QStringLiteral("Edited") });
    change.fields.insert(QStringLiteral("Year"), { QStringLiteral("1987") });
    const WriteResult wrote = undo.write(file, change);
    undo.end();
    QCOMPARE(int(wrote.status), int(WriteResult::Status::Ok));

    const TagUndo::Outcome outcome = undo.undo();
    QCOMPARE(outcome.restored, QStringList({ file }));
    const Said after = said(file);
    QCOMPARE(shown(after.fields), shown(before.fields));
    QCOMPARE(shown(after.other), shown(before.other));
}

// W-INVALID, a removal (fix-81): Remove Tags with "All tags" names every other key, the second
// names and a key outside printable ASCII among them; the change is written, and the file then says
// nothing. Undo brings every field and every other key back.
void TagUndoSecondNamesTest::removeAllThenUndoBringsBackEverything_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::newRow("mp3 (a performer whose instrument is not ASCII)")
        << QStringLiteral("twohomes.mp3");
    QTest::newRow("flac") << QStringLiteral("twohomes.flac");
    QTest::newRow("m4a (WORK, the work's name)") << QStringLiteral("twohomes.m4a");
    QTest::newRow("org.flac") << QStringLiteral("twohomes-org.flac");
}

void TagUndoSecondNamesTest::removeAllThenUndoBringsBackEverything()
{
    QFETCH(QString, fixture);
    const QString file = copy(fixture.toUtf8().constData());
    const Said before = said(file);
    QVERIFY(before.read);
    if (fixture == QLatin1String("twohomes.mp3"))
        QCOMPARE(before.other.value(s(u"PERFORMER:BODHRÁN")), QStringList({ s(u"A Drummer") }));

    linuxbee::ReadOptions options;
    options.pictures = false;
    options.pictureData = false;
    const TrackTags tags = linuxbee::readTags(file, options).tags;
    RemoveOptions all;
    all.allTags = true;
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Remove Tags"));
    const WriteResult wrote = undo.write(file, linuxbee::removeTags(tags, all));
    undo.end();
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    const Said emptied = said(file);
    QVERIFY2(emptied.fields.isEmpty(), qPrintable(shown(emptied.fields)));
    QVERIFY2(emptied.other.isEmpty(), qPrintable(shown(emptied.other)));

    const TagUndo::Outcome outcome = undo.undo();
    QCOMPARE(outcome.restored, QStringList({ file }));
    const Said after = said(file);
    QCOMPARE(shown(after.fields), shown(before.fields));
    QCOMPARE(shown(after.other), shown(before.other));
}

// W-INVALID, a removal (fix-81): a second name, WORK, or a key outside printable ASCII, named alone
// with an empty list, is taken out (in any letters); every field, and every other key, stays.
void TagUndoSecondNamesTest::aSecondNameIsTakenOutByAPlainChange_data()
{
    QTest::addColumn<QString>("fixture");
    QTest::addColumn<QString>("key");
    QTest::newRow("mp3 PUBLISHER") << QStringLiteral("twohomes.mp3") << QStringLiteral("PUBLISHER");
    QTest::newRow("mp3 publisher (any case)")
        << QStringLiteral("twohomes.mp3") << QStringLiteral("publisher");
    QTest::newRow("mp3 a key outside printable ASCII")
        << QStringLiteral("twohomes.mp3") << s(u"PERFORMER:BODHRÁN");
    QTest::newRow("flac TOTALTRACKS")
        << QStringLiteral("twohomes.flac") << QStringLiteral("TOTALTRACKS");
    QTest::newRow("m4a WORK") << QStringLiteral("twohomes.m4a") << QStringLiteral("WORK");
}

void TagUndoSecondNamesTest::aSecondNameIsTakenOutByAPlainChange()
{
    QFETCH(QString, fixture);
    QFETCH(QString, key);
    const QString file = copy(fixture.toUtf8().constData());
    const Said before = said(file);
    QVERIFY(before.read);
    const QString upper = key.toUpper();
    QVERIFY2(before.other.contains(upper), qPrintable(shown(before.other)));
    const QByteArray bytes = bytesOf(file);
    TagChanges change;
    change.other.insert(key, QStringList());
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    QVERIFY(bytesOf(file) != bytes);
    const Said after = said(file);
    QVERIFY(!after.other.contains(upper));
    QCOMPARE(shown(after.fields), shown(before.fields));
    auto rest = before.other;
    rest.remove(upper);
    QCOMPARE(shown(after.other), shown(rest));
}

// UN-PUTBACK: only a change marked putBack may take such a key out; the field it belongs to stays.
void TagUndoSecondNamesTest::aPutBackMayTakeOutASecondName()
{
    const QString file = copy("twohomes.mp3");
    TagChanges change;
    change.putBack = true;
    change.other.insert(QStringLiteral("PUBLISHER"), QStringList());
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    const Said after = said(file);
    QVERIFY(!after.other.contains(QStringLiteral("PUBLISHER")));
    QCOMPARE(after.fields.value(QStringLiteral("Publisher")), QStringList({ s(u"First Label") }));
    QCOMPARE(after.other.value(QStringLiteral("GROUPING")), QStringList({ s(u"Second Grouping") }));
}

// W-INVALID, unchanged for a plain change: giving a value to a key a field is read from, or to a
// key outside printable ASCII, is refused, and nothing is written.
void TagUndoSecondNamesTest::aSecondNameIsNotGivenAValueByAPlainChange()
{
    const QString file = copy("twohomes.mp3");
    QFile in(file);
    QVERIFY(in.open(QIODevice::ReadOnly));
    const QByteArray bytes = in.readAll();
    in.close();
    for (const QString &key :
        { QStringLiteral("PUBLISHER"), QStringLiteral("TITLE"), s(u"PERFORMER:BODHRÁN") }) {
        TagChanges change;
        change.other.insert(key, { QStringLiteral("x") });
        const WriteResult wrote = linuxbee::writeTags(file, change);
        QCOMPARE(int(wrote.status), int(WriteResult::Status::InvalidChange));
    }
    QFile again(file);
    QVERIFY(again.open(QIODevice::ReadOnly));
    QCOMPARE(again.readAll(), bytes);
}

// UN-PUTBACK: every change Undo hands its writer is marked putBack, and nothing else in the step
// is.
void TagUndoSecondNamesTest::theUndoMarksItsChangesPutBack()
{
    const QString file = copy("twohomes.mp3");
    QList<bool> marks;
    const TagUndo::Writer watch = [&marks](const QString &path, const TagChanges &changes) {
        marks.append(changes.putBack);
        return linuxbee::writeTags(path, changes);
    };
    TagUndo undo(m_scratch);
    undo.begin(QStringLiteral("Edit Tags"));
    TagChanges change;
    change.fields.insert(QStringLiteral("Publisher"), { QStringLiteral("Edited") });
    QCOMPARE(int(undo.write(file, change, watch).status), int(WriteResult::Status::Ok));
    undo.end();
    QCOMPARE(undo.undo(watch).restored, QStringList({ file }));
    QCOMPARE(marks, QList<bool>({ false, true }));
}

// W-PUTBACK: a put-back that gives a field values and gives one of its second names values too
// writes the field under the first name of its row that the change does not name. A Vorbis
// Publisher is written as ORGANIZATION (W-TABLE); with ORGANIZATION given back as a second name,
// the field goes to LABEL, and neither value is written over the other.
void TagUndoSecondNamesTest::aPutBackNeverWritesTheFieldOverItsSecondName()
{
    const QString file = copy("twohomes-org.flac");
    TagChanges change;
    change.putBack = true;
    change.fields.insert(QStringLiteral("Publisher"), { QStringLiteral("Put Back") });
    change.other.insert(QStringLiteral("ORGANIZATION"), { QStringLiteral("Second Put Back") });
    const WriteResult wrote = linuxbee::writeTags(file, change);
    QVERIFY2(wrote.status == WriteResult::Status::Ok, qPrintable(wrote.problems.join(u'|')));
    const Said after = said(file);
    QCOMPARE(after.fields.value(QStringLiteral("Publisher")), QStringList({ s(u"Put Back") }));
    QCOMPARE(
        after.other.value(QStringLiteral("ORGANIZATION")), QStringList({ s(u"Second Put Back") }));
    QVERIFY2(!after.other.contains(QStringLiteral("LABEL")), qPrintable(shown(after.other)));
}

QTEST_GUILESS_MAIN(TagUndoSecondNamesTest)
#include "tst_tagundo_secondnames.moc"
