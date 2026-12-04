// LOCKED ACCEPTANCE TEST (REMOVE-WHOLE round 3: the confirm names eight keys of a file at most, and
// the items linuxBee cannot read; the review of round 2, items 2 and 3). Written by the planner, not the builder. The builder makes these pass by changing src/,
// never by editing this file. A test believed to be wrong is reported, with the reason, and left
// alone.
//
// Expected values: docs/spec/tag-tools-dialog.md (TT-REMOVE, the warning), tag-reading.md
// (R-HIDDEN, round 3). Each file is made here byte by byte.
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <tuple>

#include "tags/tagreader.h"
#include "tags/tagwriter.h"
#include "tagtools/removetagspanel.h"
#include "tagtools/tagtooldialog.h"

using namespace linuxbee;
using namespace linuxbee::ui;

namespace {

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

void put(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
        QTest::qFail("could not write a fixture", __FILE__, __LINE__);
}

QByteArray le32(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

// ---- APEv2, by the format (apev2 2.000: a header, the items, a footer) ----

// ---- RIFF, by the format ----

// An ID3v2.4 header with `body` bytes after it, the size synchsafe; `raw` (a body under 128):
// the last size byte has its top bit set, which a synchsafe size never has.
QByteArray id3Header(quint32 body, bool raw = false)
{
    QByteArray out = QByteArray("ID3") + char(4) + char(0) + char(0);
    for (int shift = 21; shift > 0; shift -= 7)
        out += char((body >> shift) & 0x7f);
    out += raw ? char(quint8(body & 0x7f) | 0x80) : char(body & 0x7f);
    return out;
}

// basic.mp3's audio, with no tag at either end.
QByteArray mp3Audio()
{
    QByteArray audio = bytesOf(QStringLiteral(LINUXBEE_TEST_DATA "/tags/basic.mp3"));
    if (audio.startsWith("ID3")) {
        const auto b = [&](int i) { return quint32(quint8(audio.at(i)) & 0x7f); };
        audio = audio.mid(10 + int((b(6) << 21) | (b(7) << 14) | (b(8) << 7) | b(9)));
    }
    if (audio.size() >= 128 && audio.mid(audio.size() - 128, 3) == "TAG")
        audio.chop(128);
    return audio;
}


QByteArray titleFrame(const QByteArray &value)
{
    const QByteArray content = QByteArray(1, '\3') + value;
    const quint32 n = quint32(content.size());
    QByteArray size;
    for (int shift = 21; shift >= 0; shift -= 7)
        size += char((n >> shift) & 0x7f);
    return QByteArray("TIT2") + size + QByteArray(2, '\0') + content;
}

const QString kAll = QStringLiteral("Remove every tag from %1? The rating and tags that are not in "
                                   "the list go too. Embedded pictures stay. Undo brings them back, "
                                   "until the next tag change or until the program closes.");

EditTarget targetOf(const QString &path, qint64 id)
{
    EditTarget t;
    t.id = id;
    t.path = path;
    ReadOptions o;
    o.pictures = false;
    o.pictureData = false;
    t.tags = readTags(path, o).tags;
    return t;
}

// What Apply asked, with All tags ticked; the answer is no, so nothing is saved.
QStringList askedFor(const QList<EditTarget> &targets, int *saves)
{
    auto *panel = new RemoveTagsPanel;
    TagToolDialog d(panel, targets);
    QCheckBox *all = panel->findChild<QCheckBox *>(QStringLiteral("allTagsBox"));
    if (!all)
        return { QStringLiteral("no allTagsBox") };
    all->setChecked(true);
    d.setSaver([saves](const QString &, const TagChanges &) {
        ++*saves;
        WriteResult r;
        r.status = WriteResult::Status::Ok;
        return r;
    });
    QStringList asked;
    d.setConfirm([&asked](const QString &question) {
        asked.append(question);
        return false;
    });
    if (d.apply())
        asked.append(QStringLiteral("apply said yes"));
    return asked;
}

QByteArray apeItems(const QList<std::tuple<quint32, QByteArray, QByteArray>> &items)
{
    QByteArray body;
    for (const auto &[flags, key, value] : items)
        body += le32(quint32(value.size())) + le32(flags) + key + '\0' + value;
    const quint32 size = quint32(body.size() + 32);
    const auto edge = [&](quint32 flags) {
        return QByteArray("APETAGEX") + le32(2000) + le32(size) + le32(quint32(items.size()))
            + le32(flags) + QByteArray(8, '\0');
    };
    return edge(0xA0000000u) + body + edge(0x80000000u);
}

}

class TagRemoveHiddenRound3Test : public QObject {
    Q_OBJECT
private slots:
    void theConfirmNamesEightKeysAndWhatCannotBeRead();

private:
    QTemporaryDir m_dir;
};

void TagRemoveHiddenRound3Test::theConfirmNamesEightKeysAndWhatCannotBeRead()
{
    // Ten APEv2 keys the file does not show, and one binary item: the confirm names eight keys, then
    // "and 2 more", then the item it cannot read (the box stays the height of a few lines).
    QList<std::tuple<quint32, QByteArray, QByteArray>> items;
    for (int i = 1; i <= 10; ++i)
        items.append({ 0u, QByteArray("Key") + QByteArray::number(i).rightJustified(2, '0'), "value" });
    items.append({ 2u, "Blob", "\x01\x02" });
    const QByteArray frame = titleFrame("id3 title");
    const QString path = m_dir.filePath(QStringLiteral("many.mp3"));
    put(path, id3Header(quint32(frame.size())) + frame + mp3Audio() + apeItems(items));
    int saves = 0;
    const QStringList asked = askedFor({ targetOf(path, 1) }, &saves);
    QCOMPARE(asked,
        QStringList { QStringLiteral("Remove all also deletes tags linuxBee does not show: many.mp3, its "
                                     "APEv2 tag (KEY01, KEY02, KEY03, KEY04, KEY05, KEY06, KEY07, KEY08, "
                                     "and 2 more; 1 item linuxBee cannot read).\n\n")
            + kAll.arg(QStringLiteral("1 file")) });
    QCOMPARE(saves, 0);
}

QTEST_MAIN(TagRemoveHiddenRound3Test)
#include "tst_ui_tagremove_hidden_round3.moc"
