#include "tags/storageentries_p.h"

#include <algorithm>
#include <vector>

#include <QFile>

#include <apeitem.h>
#include <apetag.h>
#include <commentsframe.h>
#include <fileref.h>
#include <flacfile.h>
#include <id3v2header.h>
#include <id3v2tag.h>
#include <mp4atom.h>
#include <mp4file.h>
#include <mp4item.h>
#include <mp4itemfactory.h>
#include <mp4tag.h>
#include <mpegfile.h>
#include <opusfile.h>
#include <textidentificationframe.h>
#include <unsynchronizedlyricsframe.h>
#include <vorbisfile.h>
#include <wavfile.h>
#include <wavpackfile.h>
#include <xiphcomment.h>

#include "tags/mp4raw.h"

// Contract: docs/spec/tag-undo.md (UN-RAW), docs/spec/tag-writing.md (W-PUTBACK-ENTRIES).
namespace linuxbee::tags {

namespace {

QString q(const TagLib::String &text)
{
    return QString::fromUtf8(text.toCString(true));
}

TagLib::String t(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    return TagLib::String(utf8.constData(), TagLib::String::UTF8);
}

QStringList qList(const TagLib::StringList &list)
{
    QStringList out;
    for (const TagLib::String &one : list)
        out.append(q(one));
    return out;
}

TagLib::StringList tList(const QStringList &list)
{
    TagLib::StringList out;
    for (const QString &one : list)
        out.append(t(one));
    return out;
}

// A key as the reader names it: upper case, in Unicode as the reader does it.
QString upperOf(const TagLib::String &key)
{
    return q(key).toUpper();
}

QString idOf(const TagLib::ByteVector &id)
{
    return QString::fromLatin1(id.data(), qsizetype(id.size()));
}

// What was found for the wanted keys, and which keys cannot be kept by name.
struct Collector {
    QSet<QString> wanted;
    QMap<QString, QList<StorageEntry>> found;
    QSet<QString> unkeepable;

    bool wants(const QString &key) const { return wanted.contains(key); }
    void add(const QString &key, const StorageEntry &entry) { found[key].append(entry); }

    StorageEntries result() const
    {
        StorageEntries out;
        for (const QString &key : wanted) {
            if (!unkeepable.contains(key))
                out.insert(key, found.value(key));
        }
        return out;
    }
};

bool isIdOfPeople(const QString &id)
{
    return id == QLatin1String("TIPL") || id == QLatin1String("TMCL")
        || id == QLatin1String("IPLS");
}

// ---- ID3v2 ---------------------------------------------------------------------------------

// The entry a frame is, for a key it reads into. Nothing for a kind of frame this does not make
// again under its name.
std::optional<StorageEntry> id3EntryOf(
    const TagLib::ID3v2::Frame *frame, const QString &key, const TagLib::PropertyMap &props)
{
    using namespace TagLib::ID3v2;
    if (const auto *user = dynamic_cast<const UserTextIdentificationFrame *>(frame)) {
        TagLib::StringList fields = user->fieldList();
        if (!fields.isEmpty())
            fields.erase(fields.begin()); // the description
        return StorageEntry { QStringLiteral("TXXX:") + q(user->description()), qList(fields) };
    }
    const auto languageOf = [](const TagLib::ByteVector &language) -> std::optional<QString> {
        if (language.size() != 3)
            return std::nullopt;
        return QString::fromLatin1(language.data(), 3);
    };
    if (const auto *comment = dynamic_cast<const CommentsFrame *>(frame)) {
        const std::optional<QString> language = languageOf(comment->language());
        if (!language)
            return std::nullopt;
        return StorageEntry { QStringLiteral("COMM:") + *language + QLatin1Char(':')
                + q(comment->description()),
            { q(comment->text()) } };
    }
    if (const auto *lyrics = dynamic_cast<const UnsynchronizedLyricsFrame *>(frame)) {
        const std::optional<QString> language = languageOf(lyrics->language());
        if (!language)
            return std::nullopt;
        return StorageEntry { QStringLiteral("USLT:") + *language + QLatin1Char(':')
                + q(lyrics->description()),
            { q(lyrics->text()) } };
    }
    if (const auto *text = dynamic_cast<const TextIdentificationFrame *>(frame)) {
        const QString id = idOf(frame->frameID());
        if (isIdOfPeople(id)) {
            // UN-RAW 1: a list of people is one entry; for a key it is that key's pairs.
            for (const auto &prop : props) {
                if (upperOf(prop.first) == key)
                    return StorageEntry { id, qList(prop.second) };
            }
            return std::nullopt;
        }
        if (id.size() == 4 && id.at(0) == QLatin1Char('T'))
            return StorageEntry { id, qList(text->fieldList()) };
    }
    return std::nullopt;
}

void collectId3(TagLib::ID3v2::Tag *tag, Collector &into)
{
    if (!tag)
        return;
    for (const TagLib::ID3v2::Frame *frame : tag->frameList()) {
        const TagLib::PropertyMap props = FrameProperties::of(frame);
        QSet<QString> hit;
        for (const auto &prop : props) {
            const QString key = upperOf(prop.first);
            if (into.wants(key))
                hit.insert(key);
        }
        for (const QString &key : std::as_const(hit)) {
            if (const std::optional<StorageEntry> entry = id3EntryOf(frame, key, props))
                into.add(key, *entry);
            else
                into.unkeepable.insert(key);
        }
    }
}

// W-PUTBACK-ENTRIES: every frame that reads into `key` is taken out. A list of people loses the
// pairs of the key's role only, as a write of the key's values does (W-ONLY).
void removeId3Key(TagLib::ID3v2::Tag *tag, const QString &key)
{
    TagLib::ByteVector listId;
    TagLib::String role;
    const bool people = listOfPeopleFor(t(key), listId, role);
    if (people)
        rewriteListOfPeople(tag, listId, role, TagLib::StringList());
    std::vector<TagLib::ID3v2::Frame *> mine;
    for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
        if (people && isIdOfPeople(idOf(frame->frameID())))
            continue;
        for (const auto &prop : FrameProperties::of(frame)) {
            if (upperOf(prop.first) == key) {
                mine.push_back(frame);
                break;
            }
        }
    }
    for (TagLib::ID3v2::Frame *frame : mine)
        tag->removeFrame(frame, true);
}

bool addId3Entry(TagLib::ID3v2::Tag *tag, const QString &key, const StorageEntry &entry)
{
    using namespace TagLib::ID3v2;
    const QString &name = entry.name;
    if (name.startsWith(QLatin1String("TXXX:"))) {
        tag->addFrame(new UserTextIdentificationFrame(
            t(name.mid(5)), tList(entry.values), TagLib::String::UTF8));
        return true;
    }
    const bool comment = name.startsWith(QLatin1String("COMM:"));
    if (comment || name.startsWith(QLatin1String("USLT:"))) {
        if (name.size() < 9 || name.at(8) != QLatin1Char(':'))
            return false;
        const QByteArray language = name.mid(5, 3).toLatin1();
        const TagLib::ByteVector languageBytes(language.constData(), 3);
        const TagLib::String description = t(name.mid(9));
        const TagLib::String text = t(entry.values.join(QLatin1Char('\n')));
        if (comment) {
            auto *frame = new CommentsFrame(TagLib::String::UTF8);
            frame->setLanguage(languageBytes);
            frame->setDescription(description);
            frame->setText(text);
            tag->addFrame(frame);
        } else {
            auto *frame = new UnsynchronizedLyricsFrame(TagLib::String::UTF8);
            frame->setLanguage(languageBytes);
            frame->setDescription(description);
            frame->setText(text);
            tag->addFrame(frame);
        }
        return true;
    }
    if (isIdOfPeople(name)) {
        TagLib::ByteVector listId;
        TagLib::String role;
        if (!listOfPeopleFor(t(key), listId, role))
            return false;
        rewriteListOfPeople(tag, listId, role, tList(entry.values));
        return true;
    }
    if (name.size() == 4 && name.at(0) == QLatin1Char('T')) {
        for (const QChar c : name) {
            if (!((c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
                    || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))))
                return false;
        }
        // In an ID3v2.3 tag a TDRC or TDOR frame is not one: it is stored as TYER or TORY holding
        // the whole text (Known and left, UN-RAW). Written as such, the tag library has no frame
        // of this version to take apart into a year and a day, and none appears from nowhere.
        QString written = name;
        if (tag->header() && tag->header()->majorVersion() == 3) {
            if (name == QLatin1String("TDRC"))
                written = QStringLiteral("TYER");
            else if (name == QLatin1String("TDOR"))
                written = QStringLiteral("TORY");
        }
        const QByteArray id = written.toLatin1();
        auto *frame = new TextIdentificationFrame(
            TagLib::ByteVector(id.constData(), 4), TagLib::String::UTF8);
        frame->setText(tList(entry.values));
        tag->addFrame(frame);
        return true;
    }
    return false;
}

// ---- MPEG-4 --------------------------------------------------------------------------------

// The factory takes and gives item names as bytes. A freeform name (----:mean:name) is UTF-8; an
// atom's four letters are Latin-1 (the first may be a copyright sign, one byte).
TagLib::ByteVector itemNameBytes(const TagLib::String &name)
{
    return name.data(
        name.startsWith(TagLib::String("----:")) ? TagLib::String::UTF8 : TagLib::String::Latin1);
}

// The item that is written again for an entry of `key`, under the entry's name. A freeform item
// is text; an atom is made by the tag library from the key and the values, and must come out under
// the name it had.
std::optional<TagLib::MP4::Item> mp4ItemFor(const QString &key, const StorageEntry &entry)
{
    const TagLib::String name = t(entry.name);
    if (name.startsWith(TagLib::String("----:"))) {
        TagLib::MP4::Item item { tList(entry.values) };
        item.setAtomDataType(TagLib::MP4::TypeUTF8);
        return item;
    }
    const auto made
        = TagLib::MP4::ItemFactory::instance()->itemFromProperty(t(key), tList(entry.values));
    if (made.first.isEmpty() || !made.second.isValid() || made.first != itemNameBytes(name))
        return std::nullopt;
    return made.second;
}

void collectMp4(TagLib::MP4::Tag *tag, Collector &into)
{
    if (!tag)
        return;
    const TagLib::MP4::ItemFactory *factory = TagLib::MP4::ItemFactory::instance();
    for (const auto &item : tag->itemMap()) {
        // R-RAW: an item that is not text is not shown, and is no key's entry.
        if (isRawFreeformItem(item.second))
            continue;
        const auto read = factory->itemToProperty(itemNameBytes(item.first), item.second);
        if (read.first.isEmpty())
            continue;
        const QString key = upperOf(read.first);
        if (!into.wants(key))
            continue;
        const StorageEntry entry { q(item.first), qList(read.second) };
        // It is kept by name only when writing it again gives back what was read.
        const std::optional<TagLib::MP4::Item> again = mp4ItemFor(key, entry);
        bool same = again.has_value();
        if (same && item.first.startsWith(TagLib::String("----:")))
            same = item.second.type() == TagLib::MP4::Item::Type::StringList;
        if (same) {
            const auto back = factory->itemToProperty(itemNameBytes(item.first), *again);
            same = upperOf(back.first) == key && back.second == read.second;
        }
        if (same)
            into.add(key, entry);
        else
            into.unkeepable.insert(key);
    }
}

void removeMp4Key(TagLib::MP4::Tag *tag, const QString &key)
{
    const TagLib::MP4::ItemFactory *factory = TagLib::MP4::ItemFactory::instance();
    std::vector<TagLib::String> mine;
    for (const auto &item : tag->itemMap()) {
        if (isRawFreeformItem(item.second))
            continue;
        const auto read = factory->itemToProperty(itemNameBytes(item.first), item.second);
        if (!read.first.isEmpty() && upperOf(read.first) == key)
            mine.push_back(item.first);
    }
    for (const TagLib::String &name : mine)
        tag->removeItem(name);
}

// ---- Vorbis comments -----------------------------------------------------------------------

void collectXiph(TagLib::Ogg::XiphComment *xiph, Collector &into)
{
    if (!xiph)
        return;
    for (const auto &field : xiph->fieldListMap()) {
        const QString key = upperOf(field.first);
        if (!into.wants(key))
            continue;
        for (const TagLib::String &value : field.second)
            into.add(key, { q(field.first), { q(value) } }); // one entry for each value
    }
}

void removeXiphKey(TagLib::Ogg::XiphComment *xiph, const QString &key)
{
    std::vector<TagLib::String> mine;
    for (const auto &field : xiph->fieldListMap()) {
        if (upperOf(field.first) == key)
            mine.push_back(field.first);
    }
    for (const TagLib::String &name : mine)
        xiph->removeFields(name);
}

bool addXiphEntry(TagLib::Ogg::XiphComment *xiph, const StorageEntry &entry)
{
    const TagLib::String name = t(entry.name);
    for (const QString &value : entry.values)
        xiph->addField(name, t(value), false);
    // A name the format cannot have is ignored by the tag library: it is not written, and the save
    // is not Ok.
    const auto found = xiph->fieldListMap().find(name.upper());
    return found != xiph->fieldListMap().end()
        && qsizetype(found->second.size()) >= entry.values.size();
}

// ---- APEv2 ---------------------------------------------------------------------------------

// The key the tag library reads an APEv2 item as (DISC is DISCNUMBER, and so on); empty for an
// item it does not read as text.
QString apeKeyOf(const TagLib::APE::Item &item)
{
    TagLib::APE::Tag probe;
    probe.setItem(item.key(), item);
    const TagLib::PropertyMap props = probe.properties();
    if (props.size() != 1)
        return { };
    return upperOf(props.begin()->first);
}

void collectApe(TagLib::APE::Tag *tag, Collector &into)
{
    if (!tag)
        return;
    for (const auto &item : tag->itemListMap()) {
        if (item.second.type() != TagLib::APE::Item::Text)
            continue;
        const QString key = apeKeyOf(item.second);
        if (key.isEmpty() || !into.wants(key))
            continue;
        into.add(key, { q(item.second.key()), qList(item.second.values()) });
    }
}

void removeApeKey(TagLib::APE::Tag *tag, const QString &key)
{
    std::vector<TagLib::String> mine;
    for (const auto &item : tag->itemListMap()) {
        if (item.second.type() == TagLib::APE::Item::Text && apeKeyOf(item.second) == key)
            mine.push_back(item.first);
    }
    for (const TagLib::String &name : mine)
        tag->removeItem(name);
}

// The format's own rule for an item's key: two to 255 printable characters.
bool isApeKey(const QString &name)
{
    if (name.size() < 2 || name.size() > 255)
        return false;
    for (const QChar c : name) {
        if (c.unicode() < 0x20 || c.unicode() > 0x7E)
            return false;
    }
    return true;
}

bool anyKept(const StorageEntries &entries)
{
    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        if (!it.value().isEmpty())
            return true;
    }
    return false;
}

}

TagLib::String lowerOf(const TagLib::String &text)
{
    return t(q(text).toLower());
}

bool listOfPeopleFor(const TagLib::String &key, TagLib::ByteVector &frameId, TagLib::String &role)
{
    const auto &people = TagLib::ID3v2::TextIdentificationFrame::involvedPeopleMap();
    const auto found = people.find(key);
    if (found != people.end()) {
        frameId = TagLib::ByteVector("TIPL");
        role = lowerOf(found->second);
        return true;
    }
    if (key.startsWith(TagLib::String("PERFORMER:"))) {
        frameId = TagLib::ByteVector("TMCL");
        role = lowerOf(key.substr(10));
        return true;
    }
    return false;
}

void rewriteListOfPeople(TagLib::ID3v2::Tag *tag, const TagLib::ByteVector &frameId,
    const TagLib::String &role, const TagLib::StringList &values)
{
    TagLib::ID3v2::TextIdentificationFrame *frame = nullptr;
    const TagLib::ID3v2::FrameList held = tag->frameList(frameId);
    if (!held.isEmpty())
        frame = dynamic_cast<TagLib::ID3v2::TextIdentificationFrame *>(held.front());

    TagLib::StringList kept;
    if (frame) {
        const TagLib::StringList fields = frame->fieldList();
        for (unsigned int i = 0; i < fields.size(); i += 2) {
            // An odd last text has no name beside it: it is nobody's pair, and stays.
            if (i + 1 < fields.size() && fields[i].upper() == role.upper())
                continue;
            kept.append(fields[i]);
            if (i + 1 < fields.size())
                kept.append(fields[i + 1]);
        }
    }
    for (const TagLib::String &value : values) {
        kept.append(role);
        kept.append(value);
    }

    if (kept.isEmpty()) {
        if (frame)
            tag->removeFrame(frame, true);
        return;
    }
    if (!frame) {
        frame = new TagLib::ID3v2::TextIdentificationFrame(frameId, TagLib::String::UTF8);
        tag->addFrame(frame);
    }
    frame->setText(kept);
}

bool storageEntriesCover(TagLib::File *file)
{
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file))
        return mpeg->hasID3v2Tag() || !mpeg->hasID3v1Tag();
    if (dynamic_cast<TagLib::RIFF::WAV::File *>(file))
        return true; // UN-WHOLE-TAG: an INFO chunk is kept whole, so the ID3 chunk is covered
    if (auto *mp4 = dynamic_cast<TagLib::MP4::File *>(file))
        return mp4->tag() != nullptr;
    if (auto *flac = dynamic_cast<TagLib::FLAC::File *>(file))
        return !flac->hasID3v2Tag() && !flac->hasID3v1Tag();
    if (dynamic_cast<TagLib::Ogg::Vorbis::File *>(file)
        || dynamic_cast<TagLib::Ogg::Opus::File *>(file))
        return true;
    if (auto *wavpack = dynamic_cast<TagLib::WavPack::File *>(file))
        return !wavpack->hasID3v1Tag();
    return false;
}

std::optional<StorageEntries> readStorageEntries(TagLib::File *file, const QStringList &keys)
{
    if (!file || !storageEntriesCover(file))
        return std::nullopt;
    Collector into;
    for (const QString &key : keys)
        into.wanted.insert(key.toUpper());
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file)) {
        if (mpeg->hasID3v2Tag())
            collectId3(mpeg->ID3v2Tag(), into);
    } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file)) {
        if (wav->hasID3v2Tag())
            collectId3(wav->ID3v2Tag(), into);
    } else if (auto *mp4 = dynamic_cast<TagLib::MP4::File *>(file)) {
        collectMp4(mp4->tag(), into);
    } else if (auto *flac = dynamic_cast<TagLib::FLAC::File *>(file)) {
        collectXiph(flac->xiphComment(false), into);
    } else if (auto *vorbis = dynamic_cast<TagLib::Ogg::Vorbis::File *>(file)) {
        collectXiph(vorbis->tag(), into);
    } else if (auto *opus = dynamic_cast<TagLib::Ogg::Opus::File *>(file)) {
        collectXiph(opus->tag(), into);
    } else if (auto *wavpack = dynamic_cast<TagLib::WavPack::File *>(file)) {
        if (wavpack->hasAPETag())
            collectApe(wavpack->APETag(false), into);
    }
    return into.result();
}

std::optional<StorageEntries> readStorageEntries(const QString &path, const QStringList &keys)
{
    try {
        keepRawFreeformItems();
        const QByteArray name = QFile::encodeName(path);
        TagLib::FileRef ref(name.constData(), false);
        if (ref.isNull() || !ref.file() || !ref.file()->isValid())
            return std::nullopt;
        return readStorageEntries(ref.file(), keys);
    } catch (...) {
        return std::nullopt;
    }
}

bool sameStorageEntries(const StorageEntries &have, const StorageEntries &wanted)
{
    const auto before = [](const StorageEntry &a, const StorageEntry &b) {
        return a.name != b.name ? a.name < b.name : a.values < b.values;
    };
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const auto found = have.constFind(it.key());
        if (found == have.cend())
            return false;
        QList<StorageEntry> a = found.value();
        QList<StorageEntry> b = it.value();
        std::sort(a.begin(), a.end(), before);
        std::sort(b.begin(), b.end(), before);
        if (a != b)
            return false;
    }
    return true;
}

bool putStorageEntries(TagLib::File *file, const StorageEntries &entries)
{
    if (entries.isEmpty())
        return true;
    if (!file || !storageEntriesCover(file))
        return false;
    const bool some = anyKept(entries);

    TagLib::ID3v2::Tag *id3 = nullptr;
    bool isId3 = false;
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file)) {
        isId3 = true;
        id3 = mpeg->ID3v2Tag(some);
    } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file)) {
        isId3 = true;
        id3 = wav->ID3v2Tag();
    }
    if (isId3) {
        if (!id3)
            return !some;
        for (auto it = entries.cbegin(); it != entries.cend(); ++it)
            removeId3Key(id3, it.key());
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            for (const StorageEntry &entry : it.value()) {
                if (!addId3Entry(id3, it.key(), entry))
                    return false;
            }
        }
        return true;
    }

    if (auto *mp4 = dynamic_cast<TagLib::MP4::File *>(file)) {
        TagLib::MP4::Tag *tag = mp4->tag();
        if (!tag)
            return false;
        for (auto it = entries.cbegin(); it != entries.cend(); ++it)
            removeMp4Key(tag, it.key());
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            for (const StorageEntry &entry : it.value()) {
                const std::optional<TagLib::MP4::Item> item = mp4ItemFor(it.key(), entry);
                if (!item)
                    return false;
                const TagLib::String name = t(entry.name);
                // W-RAW: a raw item is never taken out, and never replaced.
                const auto &items = tag->itemMap();
                const auto there = items.find(name);
                if (there != items.end() && isRawFreeformItem(there->second))
                    return false;
                tag->setItem(name, *item);
            }
        }
        return true;
    }

    TagLib::Ogg::XiphComment *xiph = nullptr;
    bool isXiph = false;
    if (auto *flac = dynamic_cast<TagLib::FLAC::File *>(file)) {
        isXiph = true;
        xiph = flac->xiphComment(some);
    } else if (auto *vorbis = dynamic_cast<TagLib::Ogg::Vorbis::File *>(file)) {
        isXiph = true;
        xiph = vorbis->tag();
    } else if (auto *opus = dynamic_cast<TagLib::Ogg::Opus::File *>(file)) {
        isXiph = true;
        xiph = opus->tag();
    }
    if (isXiph) {
        if (!xiph)
            return !some;
        for (auto it = entries.cbegin(); it != entries.cend(); ++it)
            removeXiphKey(xiph, it.key());
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            for (const StorageEntry &entry : it.value()) {
                if (!addXiphEntry(xiph, entry))
                    return false;
            }
        }
        return true;
    }

    if (auto *wavpack = dynamic_cast<TagLib::WavPack::File *>(file)) {
        TagLib::APE::Tag *tag = wavpack->APETag(some);
        if (!tag)
            return !some;
        for (auto it = entries.cbegin(); it != entries.cend(); ++it)
            removeApeKey(tag, it.key());
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            for (const StorageEntry &entry : it.value()) {
                if (!isApeKey(entry.name))
                    return false;
                const TagLib::String name = t(entry.name);
                tag->setItem(name, TagLib::APE::Item(name, tList(entry.values)));
            }
        }
        return true;
    }
    return false;
}

}
