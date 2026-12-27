#include "tagwriter.h"

#include "files/names.h"
#include "remote/guard.h"
#include "remote/remote.h"
#include "tags/savecopy.h"
#include "tags/tagwriter_p.h"

#include <algorithm>
#include <cerrno>
#include <memory>
#include <vector>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <commentsframe.h>
#include <fileref.h>
#include <id3v1tag.h>
#include <id3v2.h>
#include <id3v2frame.h>
#include <id3v2framefactory.h>
#include <id3v2header.h>
#include <id3v2tag.h>
#include <mp4file.h>
#include <mp4item.h>
#include <mp4itemfactory.h>
#include <mp4tag.h>
#include <mpegfile.h>
#include <popularimeterframe.h>
#include <textidentificationframe.h>
#include <tiostream.h>
#include <tpropertymap.h>
#include <tstringlist.h>
#include <tvariant.h>
#include <unsynchronizedlyricsframe.h>
#include <wavfile.h>
#include <wavpackfile.h>
#include <apeitem.h>
#include <apetag.h>

#include "catalogue.h"
#include "changes.h"
#include "mp4raw.h"
#include "storageentries_p.h"
#include "tagreader.h"
#include "wholetags.h"

namespace linuxbee {

namespace {

using tags::FrameProperties;
using tags::KeyFamily;
using tags::listOfPeopleFor;
using tags::rewriteListOfPeople;

// W-TABLE: the family decides the keys. MP3 and WAV carry ID3v2; FLAC, Ogg, Opus
// and Speex carry Vorbis comments; MPEG-4 and WavPack carry atoms and APEv2 items.
KeyFamily familyOf(const QString &format)
{
    if (format == QLatin1String("mp3") || format == QLatin1String("wav"))
        return KeyFamily::Id3v2;
    if (format == QLatin1String("flac") || format == QLatin1String("ogg")
        || format == QLatin1String("opus") || format == QLatin1String("spx"))
        return KeyFamily::Vorbis;
    return KeyFamily::Mp4Ape;
}

TagLib::String tagString(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    return TagLib::String(utf8.constData(), TagLib::String::UTF8);
}

TagLib::StringList tagList(const QStringList &values)
{
    TagLib::StringList list;
    for (const QString &value : values)
        list.append(tagString(value));
    return list;
}

bool isNumberField(const QString &field)
{
    return field == QLatin1String("Track#") || field == QLatin1String("Track Count")
        || field == QLatin1String("Disc#") || field == QLatin1String("Disc Count");
}

// W-NUMBERS: "n/total"; a count with no number is "/total", and a bare n has no count.
QString composeNumber(const QString &number, const QString &total)
{
    if (total.isEmpty())
        return number;
    return number + QLatin1Char('/') + total;
}

// W-SECONDNAME: the key a field is written under. Its own (`own`) unless the change also names,
// in `other`, one of the keys the field is read from: then the first key of the field's row that
// the change does not name, so that neither is written over the other. Where the change names
// every key of the row, the field keeps its own key.
QString homeOf(
    const QString &field, KeyFamily family, const tags::CheckedChanges &checked, const QString &own)
{
    const QStringList row = tags::readKeys(field, family);
    bool named = false;
    for (const QString &key : row)
        named = named || checked.other.contains(key);
    if (!named)
        return own;
    for (const QString &key : row) {
        if (!checked.other.contains(key))
            return key;
    }
    return own;
}

// W-FIELDS: every key of the map that is `upperKey` once upper-cased. The tag library upper-cases
// ASCII letters alone, so the key as the file holds it may differ from the one the reader shows.
std::vector<TagLib::String> keysMatching(const TagLib::PropertyMap &map, const QString &upperKey)
{
    std::vector<TagLib::String> found;
    for (const auto &entry : map) {
        if (QString::fromStdString(entry.first.to8Bit(true)).toUpper() == upperKey)
            found.push_back(entry.first);
    }
    return found;
}

// W-NUMBERS: a number and its count are rewritten together, from the values the
// file will have afterwards. Vorbis comments keep them apart; the other families
// hold one "n/total" text under the number's key.
void rewriteNumbers(TagLib::PropertyMap &map, const QString &numberField, const QString &totalField,
    const TrackTags &after, KeyFamily family, const tags::CheckedChanges &checked)
{
    // W-DISCTOTAL: a Vorbis DISCTOTAL the file has is kept, with the count's value.
    const bool hadDiscTotal = family == KeyFamily::Vorbis
        && totalField == QLatin1String("Disc Count")
        && map.contains(tagString(QStringLiteral("DISCTOTAL")));
    for (const QString &key : tags::readKeys(numberField, family))
        map.erase(tagString(key));
    for (const QString &key : tags::readKeys(totalField, family))
        map.erase(tagString(key));

    const QString number = after.first(numberField);
    const QString total = after.first(totalField);
    if (family == KeyFamily::Vorbis) {
        if (!number.isEmpty())
            map.insert(tagString(tags::writeKey(numberField, family)), tagList({ number }));
        if (!total.isEmpty()) {
            // W-SECONDNAME: a count is not written over a second name the change names.
            const QString totalKey
                = homeOf(totalField, family, checked, tags::writeKey(totalField, family));
            map.insert(tagString(totalKey), tagList({ total }));
            // The count is given to DISCTOTAL once: not again when it is the key it went under.
            if (hadDiscTotal && totalKey != QLatin1String("DISCTOTAL"))
                map.insert(tagString(QStringLiteral("DISCTOTAL")), tagList({ total }));
        }
        return;
    }
    const QString text = composeNumber(number, total);
    if (!text.isEmpty())
        map.insert(tagString(tags::writeKey(numberField, family)), tagList({ text }));
}

// W-RATING, every format but ID3v2: the RATING key holds stars times 20.
void rewriteRating(TagLib::PropertyMap &map, const TrackTags &after)
{
    const TagLib::String key = tagString(QStringLiteral("RATING"));
    map.erase(key);
    bool parsed = false;
    const double stars = after.first(QStringLiteral("Rating")).toDouble(&parsed);
    if (!parsed)
        return;
    map.insert(key, tagList({ QString::number(qRound(stars * 20.0)) }));
}

// W-ID3VER, Keep: the major version of the ID3v2 tag the file has now, read from the
// tag's own header before anything is changed. Only an ID3v2.3 tag gives 3; no tag, or any
// other version, gives 4. Only MP3 and WAV are asked.
TagLib::ID3v2::Version versionOfFile(TagLib::File *file)
{
    const TagLib::ID3v2::Tag *tag = nullptr;
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file)) {
        if (mpeg->hasID3v2Tag())
            tag = mpeg->ID3v2Tag();
    } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file)) {
        if (wav->hasID3v2Tag())
            tag = wav->ID3v2Tag();
    }
    if (tag && tag->header() && tag->header()->majorVersion() == 3)
        return TagLib::ID3v2::v3;
    return TagLib::ID3v2::v4;
}

// W-ID3VER: the ID3v2 version a save writes. `found` is what the file had (Keep).
TagLib::ID3v2::Version id3Version(const WriteOptions &options, TagLib::ID3v2::Version found)
{
    switch (options.id3Version) {
    case WriteOptions::Id3Version::V23:
        return TagLib::ID3v2::v3;
    case WriteOptions::Id3Version::V24:
        return TagLib::ID3v2::v4;
    case WriteOptions::Id3Version::Keep:
        break;
    }
    return found;
}

// The ID3v2 tag that holds the rating. A removal does not create a tag.
TagLib::ID3v2::Tag *id3v2TagFor(TagLib::File *file, bool create)
{
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file))
        return mpeg->ID3v2Tag(create);
    if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file))
        return wav->ID3v2Tag();
    return nullptr;
}

// W-RATING, ID3v2: the rating is one byte of the first POPM frame. Its address and counter,
// and every other POPM frame, are not touched. A file with no POPM frame gets one with an
// empty address and a counter of 0. A rating taken out sets the byte to 0 and leaves the
// frame, unless it is the only POPM frame and its counter is 0: then it goes.
void rewritePopm(TagLib::ID3v2::Tag *tag, const TrackTags &after)
{
    bool parsed = false;
    const double stars = after.first(QStringLiteral("Rating")).toDouble(&parsed);
    const int byte = parsed ? popmFromRating(stars) : 0;
    const TagLib::ID3v2::FrameList frames = tag->frameList(TagLib::ByteVector("POPM"));
    auto *first = frames.isEmpty()
        ? nullptr
        : dynamic_cast<TagLib::ID3v2::PopularimeterFrame *>(frames.front());
    if (first) {
        if (byte != 0 || first->counter() > 0 || frames.size() > 1) {
            first->setRating(byte);
        } else {
            tag->removeFrame(first, true);
        }
        return;
    }
    if (byte == 0)
        return;
    auto frame = std::make_unique<TagLib::ID3v2::PopularimeterFrame>();
    frame->setRating(byte);
    tag->addFrame(frame.release());
}

// W-RATING, TXXX:RATING, round 2: whether a TXXX frame is a RATING one that reads as a rating, that
// is, its description is RATING in any letters and its first value that is not blank reads as a
// number (R-RATING). Text that is not a rating is not the Rating, and is left where it is.
bool isRatingText(const TagLib::ID3v2::Frame *frame, QStringList *values = nullptr)
{
    const auto *user = dynamic_cast<const TagLib::ID3v2::UserTextIdentificationFrame *>(frame);
    if (!user || user->description().upper() != TagLib::String("RATING"))
        return false;
    QStringList texts;
    const TagLib::StringList fields = user->fieldList();
    bool first = true;
    for (const TagLib::String &field : fields) {
        if (first) { // the description
            first = false;
            continue;
        }
        texts.append(QString::fromUtf8(field.to8Bit(true).c_str()));
    }
    bool reads = false;
    for (const QString &text : std::as_const(texts)) {
        if (text.trimmed().isEmpty())
            continue;
        reads = ratingFromText(text).has_value();
        break;
    }
    if (reads && values)
        *values = texts;
    return reads;
}

// W-RATING, TXXX:RATING: takes out every TXXX frame described RATING, in any letters, whose text
// reads as a rating. The frames are collected first: frameList() is the tag's own list, and
// removing while walking it crashes.
void removeTextRatings(TagLib::ID3v2::Tag *tag)
{
    std::vector<TagLib::ID3v2::Frame *> doomed;
    const TagLib::ID3v2::FrameList frames = tag->frameList(TagLib::ByteVector("TXXX"));
    for (TagLib::ID3v2::Frame *frame : frames) {
        if (isRatingText(frame))
            doomed.push_back(frame);
    }
    for (TagLib::ID3v2::Frame *frame : doomed)
        tag->removeFrame(frame, true);
}

// W-RATING, "the frames whole": the tag's POPM frames, in the order they stand.
QList<RatingFrame> ratingFramesOf(const TagLib::ID3v2::Tag *tag)
{
    QList<RatingFrame> found;
    if (!tag)
        return found;
    const TagLib::ID3v2::FrameList frames = tag->frameList(TagLib::ByteVector("POPM"));
    for (const TagLib::ID3v2::Frame *frame : frames) {
        if (const auto *popm = dynamic_cast<const TagLib::ID3v2::PopularimeterFrame *>(frame)) {
            found.append({ QString::fromUtf8(popm->email().toCString(true)), popm->rating(),
                quint32(popm->counter()) });
        }
    }
    return found;
}

// W-RATING, "the frames whole": the tag's POPM frames become exactly these, in order.
void putRatingFrames(TagLib::ID3v2::Tag *tag, const QList<RatingFrame> &frames)
{
    tag->removeFrames(TagLib::ByteVector("POPM"));
    for (const RatingFrame &kept : frames) {
        auto frame = std::make_unique<TagLib::ID3v2::PopularimeterFrame>();
        frame->setEmail(tagString(kept.address));
        frame->setRating(kept.rating);
        frame->setCounter(kept.counter);
        tag->addFrame(frame.release());
    }
}

// W-ID3V1, W-ID3VER, W-WAV: how an ID3 file is saved. Other families use TagLib's
// default save.
bool saveId3(TagLib::File *file, const WriteOptions &options, TagLib::ID3v2::Version version)
{
    if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file)) {
        int kinds = TagLib::MPEG::File::ID3v2;
        if (options.writeId3v1)
            kinds |= TagLib::MPEG::File::ID3v1;
        // An APEv2 tag is not part of this change: it stays if the file has one.
        if (mpeg->hasAPETag())
            kinds |= TagLib::MPEG::File::APE;
        return mpeg->save(kinds, TagLib::File::StripOthers, version,
            options.writeId3v1 ? TagLib::File::Duplicate : TagLib::File::DoNotDuplicate);
    }
    if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(file)) {
        // W-WAV: the ID3 chunk only. No RIFF Info chunk is created, and none is stripped.
        return wav->save(TagLib::RIFF::WAV::File::ID3v2, TagLib::File::StripNone, version);
    }
    return file->save();
}

// W-PICTURES: the file's pictures become exactly this list, in order. TagLib
// writes each one under the PICTURE key of its format. `target` is the file, or, for an ID3
// file, its ID3v2 tag alone (the file would write them into an APEv2 tag as well).
template <class Target> bool writePictures(Target *target, const QList<Picture> &pictures)
{
    TagLib::List<TagLib::VariantMap> list;
    for (const Picture &picture : pictures) {
        TagLib::VariantMap map;
        map.insert(TagLib::String("data"),
            TagLib::Variant(TagLib::ByteVector(
                picture.data.constData(), static_cast<unsigned int>(picture.data.size()))));
        map.insert(TagLib::String("mimeType"), TagLib::Variant(tagString(picture.mimeType)));
        map.insert(TagLib::String("description"), TagLib::Variant(tagString(picture.description)));
        map.insert(TagLib::String("pictureType"), TagLib::Variant(tagString(picture.type)));
        list.append(map);
    }
    return target->setComplexProperties(TagLib::String("PICTURE"), list);
}

TagLib::StringList valuesOf(const TagLib::PropertyMap &map, const TagLib::String &key)
{
    const auto found = map.find(key);
    return found == map.end() ? TagLib::StringList() : found->second;
}

// W-ONLY: a key is named when the edited map holds other values for it than the map as it was
// read: a new key, a key that is gone, or other values.
TagLib::StringList namedKeys(const TagLib::PropertyMap &was, const TagLib::PropertyMap &now)
{
    TagLib::StringList named;
    auto consider = [&](const TagLib::String &key) {
        if (!named.contains(key) && valuesOf(was, key) != valuesOf(now, key))
            named.append(key);
    };
    for (const auto &entry : was)
        consider(entry.first);
    for (const auto &entry : now)
        consider(entry.first);
    return named;
}

enum class TextKind { Other, Comment, Lyrics };

// W-ONLY: the keys the tag library writes as a comment frame or a lyrics frame, a description
// after a colon included.
TextKind textKindOf(const TagLib::String &key)
{
    if (key == "COMMENT" || key.startsWith(TagLib::String("COMMENT:")))
        return TextKind::Comment;
    if (key == "LYRICS" || key.startsWith(TagLib::String("LYRICS:")))
        return TextKind::Lyrics;
    return TextKind::Other;
}

// The language and the description of a comment frame or a lyrics frame that is being replaced.
struct Replaced {
    TagLib::ByteVector language;
    TagLib::String description;
};

// W-ONLY, named: the frames of the key are taken out, and the new values are written as the tag
// library writes that key. Comments and lyrics are one frame a value (the library would make
// several into one user text frame), and a value gets a frame of its own only where it takes
// the place of a frame that was there (language and description, alike counting once); the
// values beyond the places are added to the last frame written, after a line feed.
void writeNamedKey(
    TagLib::ID3v2::Tag *tag, const TagLib::String &key, const TagLib::StringList &values)
{
    TagLib::ByteVector listId;
    TagLib::String role;
    if (listOfPeopleFor(key, listId, role)) {
        rewriteListOfPeople(tag, listId, role, values);
        // The key may be held in another frame too (some taggers write an arranger or a
        // producer as a user text frame): that frame is a frame of the key, and is taken
        // out. The value is in the list alone.
        std::vector<TagLib::ID3v2::Frame *> others;
        for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
            const TagLib::ByteVector id = frame->frameID();
            if (id == "TIPL" || id == "TMCL" || id == "IPLS")
                continue;
            if (FrameProperties::of(frame).contains(key))
                others.push_back(frame);
        }
        for (TagLib::ID3v2::Frame *frame : others)
            tag->removeFrame(frame, true);
        return;
    }

    const TextKind kind = textKindOf(key);
    std::vector<TagLib::ID3v2::Frame *> mine;
    for (TagLib::ID3v2::Frame *frame : tag->frameList()) {
        if (FrameProperties::of(frame).contains(key))
            mine.push_back(frame);
    }
    std::vector<Replaced> replaced;
    for (TagLib::ID3v2::Frame *frame : mine) {
        if (auto *comment = dynamic_cast<TagLib::ID3v2::CommentsFrame *>(frame))
            replaced.push_back({ comment->language(), comment->description() });
        else if (auto *lyrics = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame *>(frame))
            replaced.push_back({ lyrics->language(), lyrics->description() });
        tag->removeFrame(frame, true);
    }
    if (values.isEmpty())
        return;

    TagLib::ID3v2::FrameFactory *factory = TagLib::ID3v2::FrameFactory::instance();
    if (kind == TextKind::Other) {
        if (TagLib::ID3v2::Frame *frame = factory->createFrameForProperty(key, values))
            tag->addFrame(frame);
        return;
    }
    // The places are the language and description of each frame replaced, in order, two alike
    // counting once. Value n goes to place n; the values beyond the places are added to the
    // last frame written, after a line feed. With no frame replaced there is one place, the
    // frame as the tag library makes it.
    std::vector<Replaced> places;
    for (const Replaced &from : replaced) {
        bool seen = false;
        for (const Replaced &place : places)
            seen = seen
                || (place.language == from.language && place.description == from.description);
        if (!seen)
            places.push_back(from);
    }
    const size_t count = places.empty() ? 1 : places.size();
    for (size_t at = 0; at < count && at < values.size(); ++at) {
        TagLib::String text = values[static_cast<unsigned int>(at)];
        if (at + 1 == count) {
            for (size_t more = at + 1; more < values.size(); ++more) {
                text += TagLib::String("\n");
                text += values[static_cast<unsigned int>(more)];
            }
        }
        TagLib::StringList one;
        one.append(text);
        TagLib::ID3v2::Frame *frame = factory->createFrameForProperty(key, one);
        if (!frame)
            continue;
        if (!places.empty()) {
            const Replaced &from = places[at];
            if (auto *comment = dynamic_cast<TagLib::ID3v2::CommentsFrame *>(frame)) {
                comment->setLanguage(from.language);
                comment->setDescription(from.description);
            } else if (auto *lyrics
                = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame *>(frame)) {
                lyrics->setLanguage(from.language);
                lyrics->setDescription(from.description);
            }
        }
        tag->addFrame(frame);
    }
}

// W-ONLY, for an ID3 file (MP3, WAV): instead of handing the tag library the whole map to
// write anew, only the frames of the keys the change names are rewritten. `was` is the map as
// it was read, `now` the map the change makes. The ID3v1 tag, which the library's
// setProperties used to set in the same call, is set from `now` (W-ID3V1).
//
// W-PUTBACK-ENTRIES: a key in `byName` is not written here; its entries are put by name after.
void saveId3Properties(TagLib::File *file, TagLib::ID3v2::Tag *tag, const TagLib::PropertyMap &was,
    const TagLib::PropertyMap &now, const QSet<QString> &byName)
{
    TagLib::StringList named = namedKeys(was, now);

    // A value the file was read as having that the ID3v2 tag has no frame for came from another
    // tag (APEv2, or ID3v1): it is written into the ID3v2 tag too, named or not, or it would no
    // longer be shown once the file is read from the ID3v2 tag.
    auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(file);
    {
        TagLib::StringList heldKeys;
        for (const TagLib::ID3v2::Frame *frame : tag->frameList()) {
            for (const auto &entry : FrameProperties::of(frame))
                heldKeys.append(entry.first);
        }
        for (const auto &entry : now) {
            const TagLib::String &key = entry.first;
            if (!named.contains(key) && !heldKeys.contains(key) && !entry.second.isEmpty())
                named.append(key);
        }
    }

    for (const TagLib::String &key : named) {
        if (!byName.contains(QString::fromUtf8(key.toCString(true)).toUpper()))
            writeNamedKey(tag, key, valuesOf(now, key));
    }

    if (mpeg)
        mpeg->ID3v1Tag(true)->setProperties(now);
}

// W-ONLY, MPEG-4: the factory takes and gives item names as bytes, the tag's map has them as
// strings. A freeform name (----:mean:name) is UTF-8; an atom's four letters are Latin-1 (the
// first may be a copyright sign, one byte).
TagLib::ByteVector itemNameBytes(const TagLib::String &name)
{
    return name.data(
        name.startsWith(TagLib::String("----:")) ? TagLib::String::UTF8 : TagLib::String::Latin1);
}

TagLib::String itemNameString(const TagLib::ByteVector &name)
{
    return TagLib::String(name,
        name.startsWith(TagLib::ByteVector("----:")) ? TagLib::String::UTF8
                                                     : TagLib::String::Latin1);
}

// W-ONLY, MPEG-4, named: what writing one key does. Every item the tag library reads this key
// from (compared without case) is taken out, and one item is written for the new values, under
// the name the factory gives; but where an item taken out had that name in other letters, under
// its own name. When the factory cannot make an item for the values, the key's items stay as
// they are. W-RAW: an item that is not text is not shown, so it is no key's item.
struct Mp4KeyPlan {
    bool skip = false; // the factory made no item: nothing is changed
    bool failed = false; // W-FREEFORM-ANY: not even a freeform item can hold the key
    std::vector<TagLib::String> mine; // the items taken out
    TagLib::String name; // the item written (empty when the values are)
    TagLib::MP4::Item item;
};

Mp4KeyPlan planMp4Key(
    TagLib::MP4::Tag *tag, const TagLib::String &key, const TagLib::StringList &values)
{
    const TagLib::MP4::ItemFactory *factory = TagLib::MP4::ItemFactory::instance();
    Mp4KeyPlan plan;

    std::pair<TagLib::ByteVector, TagLib::MP4::Item> made;
    if (!values.isEmpty()) {
        made = factory->itemFromProperty(key, values);
        if (made.first.isEmpty() || !made.second.isValid()) {
            const QString text = QString::fromUtf8(key.toCString(true));
            if (tags::isCatalogueKey(text.toUpper())) {
                plan.skip = true;
                return plan;
            }
            // W-FREEFORM-ANY: a key the tag library has no item for is a freeform item of Apple's
            // name space, as UTF-8 text. A name with a colon in it, or with a control character, or
            // an empty one, cannot be one: the save fails, and says so.
            bool usable = !text.isEmpty();
            for (const QChar c : text)
                usable = usable && c.unicode() >= 0x20 && c != QLatin1Char(':');
            if (!usable) {
                plan.failed = true;
                return plan;
            }
            made.first = tagString(QStringLiteral("----:com.apple.iTunes:") + text)
                             .data(TagLib::String::UTF8);
            made.second = TagLib::MP4::Item(values);
            made.second.setAtomDataType(TagLib::MP4::TypeUTF8);
        }
    }

    for (const auto &entry : tag->itemMap()) {
        // W-RAW: an item that is not text is not shown, so it is no key's item.
        if (tags::isRawFreeformItem(entry.second))
            continue;
        const auto read = factory->itemToProperty(itemNameBytes(entry.first), entry.second);
        if (!read.first.isEmpty() && read.first.upper() == key.upper())
            plan.mine.push_back(entry.first);
    }
    if (values.isEmpty())
        return plan;

    plan.name = itemNameString(made.first);
    for (const TagLib::String &was : plan.mine) {
        if (was.upper() == plan.name.upper()) {
            plan.name = was;
            break;
        }
    }
    plan.item = made.second;
    return plan;
}

void writeNamedMp4Key(
    TagLib::MP4::Tag *tag, const TagLib::String &key, const TagLib::StringList &values)
{
    const Mp4KeyPlan plan = planMp4Key(tag, key, values);
    if (plan.skip)
        return;
    for (const TagLib::String &name : plan.mine)
        tag->removeItem(name);
    if (values.isEmpty())
        return;
    tag->setItem(plan.name, plan.item);
}

// W-RAW: the names of the raw items (not text, not shown) that the change would replace, because
// the item it writes has the exact name of one: the tag library holds one item per name. The
// name is the part after the name space, in the file's letters. Nothing is written here.
QStringList hiddenNamesReplaced(TagLib::MP4::Tag *tag, const TagLib::PropertyMap &was,
    const TagLib::PropertyMap &now, const QSet<QString> &byName)
{
    QStringList out;
    for (const TagLib::String &key : namedKeys(was, now)) {
        if (byName.contains(QString::fromUtf8(key.toCString(true)).toUpper()))
            continue; // W-PUTBACK-ENTRIES: its entries are put by name, over no raw item
        const TagLib::StringList values = valuesOf(now, key);
        if (values.isEmpty())
            continue; // taking a key out leaves the raw item
        const Mp4KeyPlan plan = planMp4Key(tag, key, values);
        if (plan.skip || plan.failed)
            continue;
        const auto &items = tag->itemMap();
        const auto found = items.find(plan.name);
        if (found == items.end() || !tags::isRawFreeformItem(found->second))
            continue;
        const QString full = QString::fromUtf8(plan.name.toCString(true));
        const qsizetype second = full.indexOf(QLatin1Char(':'), 5);
        const QString shown = second < 0 ? full : full.mid(second + 1);
        if (!out.contains(shown))
            out.append(shown);
    }
    return out;
}

// W-ONLY, for an MPEG-4 file: instead of handing the tag library the whole map to write anew,
// only the items of the keys the change names are rewritten.
//
// W-FREEFORM-ANY: false, with the tag as it was, when a key cannot be written even as a freeform
// item; each such key, once, is added to `unholdable`. W-PUTBACK-ENTRIES: a key in `byName` is
// left to its entries.
bool saveMp4Properties(TagLib::MP4::Tag *tag, const TagLib::PropertyMap &was,
    const TagLib::PropertyMap &now, const QSet<QString> &byName, QStringList &unholdable)
{
    std::vector<TagLib::String> keys;
    for (const TagLib::String &key : namedKeys(was, now)) {
        if (byName.contains(QString::fromUtf8(key.toCString(true)).toUpper()))
            continue;
        if (planMp4Key(tag, key, valuesOf(now, key)).failed) {
            const QString name = QString::fromUtf8(key.toCString(true));
            if (!unholdable.contains(name))
                unholdable.append(name);
            continue;
        }
        keys.push_back(key);
    }
    if (!unholdable.isEmpty())
        return false;
    for (const TagLib::String &key : keys)
        writeNamedMp4Key(tag, key, valuesOf(now, key));
    return true;
}

// WS-WRITTEN: a file the tag library writes through, byte for byte and with no buffer of its
// own. Every write is looped until its last byte is down, and one that is not is remembered in
// `failed()`; the tag library is not believed about writes. The library's own insert and remove
// move the rest of a file with writes that no override of a write call sees, so both are done
// here, through the same checked writes.
class CheckedStream : public TagLib::IOStream {
public:
    explicit CheckedStream(const QString &filePath)
        : m_name(QFile::encodeName(filePath))
        , m_fd(::open(m_name.constData(), O_RDWR | O_CLOEXEC))
    {
    }
    ~CheckedStream() override
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }

    bool failed() const { return m_failed; }

    TagLib::FileName name() const override { return m_name.constData(); }

    TagLib::ByteVector readBlock(size_t wanted) override
    {
        TagLib::ByteVector data;
        if (m_fd < 0 || wanted == 0)
            return data;
        // A block longer than one step is cut to what the file still has after the position,
        // before the buffer is sized, as the tag library's own stream does: a tag header that
        // claims 256 MB must not make a save allocate 256 MB to read a few kilobytes.
        if (wanted > kStep) {
            const TagLib::offset_t size = length();
            const TagLib::offset_t left = size > m_pos ? size - m_pos : 0;
            if (static_cast<TagLib::offset_t>(wanted) > left)
                wanted = static_cast<size_t>(left);
            if (wanted == 0)
                return data;
        }
        data.resize(static_cast<unsigned int>(wanted));
        const size_t got = readAt(data.data(), wanted, m_pos);
        data.resize(static_cast<unsigned int>(got));
        m_pos += static_cast<TagLib::offset_t>(got);
        return data;
    }

    void writeBlock(const TagLib::ByteVector &data) override
    {
        if (!writeAt(data.data(), data.size(), m_pos))
            return;
        m_pos += static_cast<TagLib::offset_t>(data.size());
    }

    void insert(const TagLib::ByteVector &data, TagLib::offset_t start, size_t replace) override
    {
        if (m_fd < 0) {
            m_failed = true;
            return;
        }
        const TagLib::offset_t end = length();
        const TagLib::offset_t put = static_cast<TagLib::offset_t>(data.size());
        if (start < 0 || start >= end) {
            m_pos = std::max<TagLib::offset_t>(start, 0);
            writeBlock(data);
            return;
        }
        const TagLib::offset_t cut
            = std::min<TagLib::offset_t>(static_cast<TagLib::offset_t>(replace), end - start);
        const TagLib::offset_t tail = start + cut;
        const TagLib::offset_t moveTo = start + put;
        if (put > cut)
            moveBackwards(tail, end, moveTo);
        else if (put < cut)
            moveForwards(tail, end, moveTo);
        if (put < cut && !m_failed)
            truncate(end - (cut - put));
        if (m_failed)
            return;
        m_pos = start;
        writeBlock(data);
    }

    void removeBlock(TagLib::offset_t start, size_t length) override
    {
        insert(TagLib::ByteVector(), start, length);
    }

    bool readOnly() const override { return false; }
    bool isOpen() const override { return m_fd >= 0; }

    void seek(TagLib::offset_t offset, Position p) override
    {
        TagLib::offset_t to = offset;
        if (p == Current)
            to = m_pos + offset;
        else if (p == End)
            to = length() + offset;
        if (to >= 0)
            m_pos = to;
    }

    TagLib::offset_t tell() const override { return m_pos; }

    TagLib::offset_t length() override
    {
        struct stat info { };
        if (m_fd < 0 || ::fstat(m_fd, &info) != 0) {
            m_failed = true;
            return 0;
        }
        return static_cast<TagLib::offset_t>(info.st_size);
    }

    void truncate(TagLib::offset_t length) override
    {
        if (m_fd < 0 || length < 0 || ::ftruncate(m_fd, static_cast<off_t>(length)) != 0)
            m_failed = true;
    }

private:
    static constexpr size_t kStep = 1024 * 1024;

    // Up to `size` bytes from `at`; fewer only at the end of the file. A read that fails is a
    // failure of the stream.
    size_t readAt(char *into, size_t size, TagLib::offset_t at)
    {
        size_t done = 0;
        while (done < size) {
            const ssize_t got
                = ::pread(m_fd, into + done, size - done, static_cast<off_t>(at) + off_t(done));
            if (got < 0 && errno == EINTR)
                continue;
            if (got < 0)
                m_failed = true;
            if (got <= 0)
                break;
            done += size_t(got);
        }
        return done;
    }

    // All of `size` bytes at `at`, or false and the failure remembered.
    bool writeAt(const char *from, size_t size, TagLib::offset_t at)
    {
        if (m_fd < 0) {
            m_failed = true;
            return false;
        }
        size_t done = 0;
        while (done < size) {
            const ssize_t put
                = ::pwrite(m_fd, from + done, size - done, static_cast<off_t>(at) + off_t(done));
            if (put < 0 && errno == EINTR)
                continue;
            if (put <= 0) {
                m_failed = true;
                return false;
            }
            done += size_t(put);
        }
        return true;
    }

    // [from, end) moves to `to` (later in the file), the last block first, so nothing is
    // written over before it has been read.
    void moveBackwards(TagLib::offset_t from, TagLib::offset_t end, TagLib::offset_t to)
    {
        QByteArray block(int(kStep), '\0');
        TagLib::offset_t top = end;
        while (top > from && !m_failed) {
            const size_t n
                = size_t(std::min<TagLib::offset_t>(top - from, TagLib::offset_t(kStep)));
            const TagLib::offset_t at = top - TagLib::offset_t(n);
            if (readAt(block.data(), n, at) != n) {
                m_failed = true; // a block that was to be read whole was not
                return;
            }
            writeAt(block.constData(), n, at + (to - from));
            top = at;
        }
    }

    // [from, end) moves to `to` (earlier in the file), the first block first.
    void moveForwards(TagLib::offset_t from, TagLib::offset_t end, TagLib::offset_t to)
    {
        QByteArray block(int(kStep), '\0');
        TagLib::offset_t at = from;
        while (at < end && !m_failed) {
            const size_t n = size_t(std::min<TagLib::offset_t>(end - at, TagLib::offset_t(kStep)));
            if (readAt(block.data(), n, at) != n) {
                m_failed = true;
                return;
            }
            writeAt(block.constData(), n, at - (from - to));
            at += TagLib::offset_t(n);
        }
    }

    QByteArray m_name;
    int m_fd = -1;
    TagLib::offset_t m_pos = 0;
    bool m_failed = false;
};

// The names an APEv2 tag's items have in the file, by the capitals the tag's map is keyed in.
using ApeNames = std::vector<std::pair<TagLib::String, TagLib::String>>;

ApeNames apeNamesOf(TagLib::File *file)
{
    ApeNames names;
    auto *wavpack = dynamic_cast<TagLib::WavPack::File *>(file);
    if (!wavpack || !wavpack->hasAPETag())
        return names;
    const TagLib::APE::ItemListMap &items = wavpack->APETag()->itemListMap();
    for (auto it = items.begin(); it != items.end(); ++it)
        names.emplace_back(it->first, it->second.key());
    return names;
}

// Every item the file had, written anew under capitals, gets the file's own spelling back.
// A key the file did not have stays as written.
void restoreApeNames(TagLib::File *file, const ApeNames &names)
{
    auto *wavpack = dynamic_cast<TagLib::WavPack::File *>(file);
    if (!wavpack || names.empty() || !wavpack->hasAPETag())
        return;
    TagLib::APE::Tag *tag = wavpack->APETag();
    for (const auto &name : names) {
        const TagLib::APE::ItemListMap &items = tag->itemListMap();
        const auto found = items.find(name.first);
        if (found == items.end() || found->second.key() == name.second)
            continue;
        TagLib::APE::Item item = found->second;
        item.setKey(name.second);
        tag->setItem(name.first, item);
    }
}

// Step 5 of spec section 1: edits the property map, then saves. The pictures are
// written only when the change names them. An ID3 file is not given the map: only the frames
// of the keys the edit changed are rewritten (W-ONLY).
// `wroteV23` is set when the tag written is ID3v2.3 (W-ID3VER, not kept).
// WS-WRITTEN: false too when any write into the copy did not put down all its bytes.
bool saveChanges(const QString &filePath, const TrackTags &now, const tags::CheckedChanges &checked,
    const TrackTags &after, const WriteOptions &options, bool picturesChanged,
    const std::optional<QList<RatingFrame>> &ratingFrames, const tags::StorageEntries &entries,
    bool putBack, bool &wroteV23, QStringList &hiddenReplaced, QStringList &unholdable)
{
    wroteV23 = false;
    const KeyFamily family = familyOf(now.format);
    // W-RAW: an MPEG-4 file opened through the stream gets the factory that keeps raw items.
    tags::keepRawFreeformItems();
    // The stream is declared first: it outlives the FileRef that writes through it.
    CheckedStream stream(filePath);
    if (!stream.isOpen())
        return false;
    TagLib::FileRef ref(&stream, false);
    if (ref.isNull() || !ref.file() || !ref.file()->isValid())
        return false;
    TagLib::File *file = ref.file();

    // W-PUTBACK-ENTRIES: the keys whose entries are put back by name, in place of their values
    // (a file this does not cover is written by values, as before).
    const bool byEntries = !entries.isEmpty() && tags::storageEntriesCover(file);
    QSet<QString> byName;
    if (byEntries) {
        for (auto it = entries.cbegin(); it != entries.cend(); ++it)
            byName.insert(it.key());
    }

    const bool id3 = family == KeyFamily::Id3v2;
    // W-ID3VER: the file's own version, found before any property is set.
    const TagLib::ID3v2::Version version
        = id3 ? id3Version(options, versionOfFile(file)) : TagLib::ID3v2::v4;
    wroteV23 = id3 && version == TagLib::ID3v2::v3;
    const bool ratingTouched = checked.fields.contains(QStringLiteral("Rating"));
    // W-RATING, TXXX:RATING: whether a POPM frame was there before anything is set.
    bool hadPopm = false;
    if (id3) {
        if (const TagLib::ID3v2::Tag *before = id3v2TagFor(file, false))
            hadPopm = !before->frameList(TagLib::ByteVector("POPM")).isEmpty();
    }
    // W-WAV, W-PUTBACK-ID3: a put-back to a WAV or an MP3 starts from what the ID3v2 tag holds
    // (an empty map where there is none), not from what the reader shows. A plain change starts
    // from what the reader shows.
    TagLib::PropertyMap map;
    if (id3 && putBack) {
        if (const TagLib::ID3v2::Tag *own = id3v2TagFor(file, false))
            map = own->properties();
    } else {
        map = file->properties();
    }
    // W-ONLY: the map as it was read, to tell which keys the change names.
    const TagLib::PropertyMap was = map;

    if (checked.fields.contains(QStringLiteral("Track#"))
        || checked.fields.contains(QStringLiteral("Track Count"))) {
        rewriteNumbers(
            map, QStringLiteral("Track#"), QStringLiteral("Track Count"), after, family, checked);
    }
    if (checked.fields.contains(QStringLiteral("Disc#"))
        || checked.fields.contains(QStringLiteral("Disc Count"))) {
        rewriteNumbers(
            map, QStringLiteral("Disc#"), QStringLiteral("Disc Count"), after, family, checked);
    }

    for (auto it = checked.fields.cbegin(); it != checked.fields.cend(); ++it) {
        const QString &field = it.key();
        if (isNumberField(field))
            continue;
        if (field == QLatin1String("Rating")) {
            // ID3v2 ratings are the POPM frame, written after setProperties.
            if (!id3)
                rewriteRating(map, after);
            continue;
        }
        // W-ONEHOME: every key the field is read from goes before the new one.
        for (const QString &key : tags::readKeys(it.key(), family))
            map.erase(tagString(key));
        const QStringList values = after.fields.value(field);
        if (!values.isEmpty()) {
            // W-SECONDNAME: not over a second name the change names.
            const QString home = homeOf(field, family, checked, tags::writeKey(field, family));
            map.insert(tagString(home), tagList(values));
        }
    }

    // W-FIELDS: an other key is matched in the file ignoring case; a new key is written as given.
    // The other keys come after the fields (W-SECONDNAME).
    for (auto it = checked.other.cbegin(); it != checked.other.cend(); ++it) {
        for (const TagLib::String &held : keysMatching(map, it.key()))
            map.erase(held);
        if (!it.value().isEmpty())
            map.insert(tagString(it.key()), tagList(it.value()));
    }

    if (id3) {
        // W-ONLY: no setProperties on the ID3v2 tag; it would write anew every frame that does
        // not come back from the map as it went in. Pictures go to the ID3v2 tag alone.
        TagLib::ID3v2::Tag *tag = id3v2TagFor(file, true);
        if (!tag)
            return false;
        saveId3Properties(file, tag, was, map, byName);
        if (picturesChanged && !writePictures(tag, after.pictures))
            return false;
    } else if (auto *mp4 = dynamic_cast<TagLib::MP4::File *>(file)) {
        // W-ONLY, MPEG-4: no setProperties; only the items of the keys the change names.
        TagLib::MP4::Tag *tag = mp4->tag();
        if (!tag)
            return false;
        // W-RAW: a change that would replace a hidden item is refused before anything is set.
        hiddenReplaced = hiddenNamesReplaced(tag, was, map, byName);
        if (!hiddenReplaced.isEmpty())
            return false;
        if (!saveMp4Properties(tag, was, map, byName, unholdable))
            return false;
        if (picturesChanged) {
            if (!writePictures(file, after.pictures))
                return false;
            // An empty list leaves no covr item; the library leaves an empty one.
            if (after.pictures.isEmpty())
                tag->removeItem(TagLib::String("covr"));
        }
    } else {
        // W-ONLY, APEv2 (WavPack): the item names as the file spelt them, to give back.
        const ApeNames apeNames = apeNamesOf(file);
        file->setProperties(map);
        if (picturesChanged && !writePictures(file, after.pictures))
            return false;
        restoreApeNames(file, apeNames);
    }
    // W-PUTBACK-ENTRIES: after the values of the other keys, the entries by their names. One that
    // cannot be held under its name fails the save.
    if (byEntries && !tags::putStorageEntries(file, entries))
        return false;
    if (id3 && ratingFrames) {
        // W-RATING, "the frames whole": they win over the Rating entry. An empty list makes no
        // tag where there is none.
        if (TagLib::ID3v2::Tag *tag = id3v2TagFor(file, !ratingFrames->isEmpty()))
            putRatingFrames(tag, *ratingFrames);
    } else if (id3 && ratingTouched) {
        const bool create = !after.first(QStringLiteral("Rating")).isEmpty();
        if (TagLib::ID3v2::Tag *tag = id3v2TagFor(file, create))
            rewritePopm(tag, after);
    }
    // W-RATING, TXXX:RATING: a Rating change that is not a put-back takes out the text frames when
    // no POPM frame was there (the text was the source) or none is left (it would be the Rating).
    if (id3 && ratingTouched && !putBack) {
        if (TagLib::ID3v2::Tag *tag = id3v2TagFor(file, false)) {
            if (!hadPopm || tag->frameList(TagLib::ByteVector("POPM")).isEmpty())
                removeTextRatings(tag);
        }
    }
    const bool saved = id3 ? saveId3(file, options, version) : file->save();
    // WS-WRITTEN: the tag library says saved; the stream says whether every byte went down.
    return saved && !stream.failed();
}

// W-ID3VER, not kept: the new version of the file (read once) against what the save meant
// it to hold. One line per catalogue field, then per other tag, that differs; sorted.
QStringList whatIsNotKept(const QString &copyPath, const TrackTags &after)
{
    ReadOptions readOptions;
    readOptions.pictures = false;
    readOptions.pictureData = false;
    const ReadResult read = readTags(copyPath, readOptions);
    if (read.status != ReadResult::Status::Ok)
        return { };

    QStringList lines;
    auto compare = [&lines](const QString &name, const QStringList &meant, const QStringList &is) {
        // A value nobody asked for is not a value that was lost.
        if (meant.isEmpty() || meant == is)
            return;
        QStringList once; // meant, with its repeats dropped
        for (const QString &value : meant)
            if (!once.contains(value))
                once.append(value);
        if (is.isEmpty())
            lines.append(name);
        else if (once == is && once != meant) // ID3v2.3 holds a value once
            lines.append(name + QStringLiteral(": a repeated value is not kept (")
                + is.join(QStringLiteral("; ")) + QLatin1Char(')'));
        else
            lines.append(name + QStringLiteral(": ") + meant.join(QStringLiteral("; "))
                + QStringLiteral(" became ") + is.join(QStringLiteral("; ")));
    };
    for (const QString &name : tagFieldNames())
        compare(name, after.fields.value(name), read.tags.fields.value(name));
    // Four keys with no ID3v2.3 frame are named as a person would write them.
    auto readable = [](const QString &key) {
        if (key == QStringLiteral("DISCSUBTITLE"))
            return QStringLiteral("Disc Subtitle");
        if (key == QStringLiteral("RELEASEDATE"))
            return QStringLiteral("Release Date");
        if (key == QStringLiteral("TAGGINGDATE"))
            return QStringLiteral("Tagging Date");
        if (key == QStringLiteral("PRODUCEDNOTICE"))
            return QStringLiteral("Produced Notice");
        return key;
    };
    for (auto it = after.other.cbegin(); it != after.other.cend(); ++it)
        compare(readable(it.key()), it.value(), read.tags.other.value(it.key()));
    lines.sort();
    return lines;
}

// WS-NAME: the new version of the file sits beside it as ".lbsave-" + six
// characters chosen at random from a-z and 0-9 + "-" + the file's own name.
// The name ends with the file's name so the extension, which tells the tag
// library the format, is kept; it begins with a dot so it is not shown.
QString scratchName(const QString &fileName)
{
    static constexpr char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    QString chosen;
    for (int i = 0; i < 6; ++i)
        chosen
            += QLatin1Char(alphabet[QRandomGenerator::global()->bounded(int(sizeof alphabet) - 1)]);
    return QStringLiteral(".lbsave-") + chosen + QLatin1Char('-') + scratchTail(fileName, 15);
}

// POSIX: force a saved file's contents, or a folder's entries, to the disk. False when
// the path cannot be opened for it or fsync fails (WS-SYNC). The descriptor is closed
// on both paths.
bool syncToDisk(const QString &path, bool isFolder)
{
    const int fd
        = ::open(QFile::encodeName(path).constData(), O_RDONLY | (isFolder ? O_DIRECTORY : 0));
    if (fd < 0)
        return false;
    const bool synced = ::fsync(fd) == 0;
    ::close(fd);
    return synced;
}

// WS-KILLED: a process that died during an earlier save of this file left its copy
// behind. Step 1 of WS-ORDER removes every file in the folder shaped exactly like
// this file's copies that nobody holds (NM-SCRATCH-HOLD: a held one is a save at work),
// and nothing else. The names are compared by hand on purpose:
// a music file's name carries [ ] * ? , which a name filter takes for wildcards.
void clearLeftovers(const QString &folder, const QString &fileName)
{
    const QString head = QStringLiteral(".lbsave-");
    const QString tail = QLatin1Char('-') + scratchTail(fileName, 15); // NM-SCRATCH
    const QStringList names = QDir(folder).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    for (const QString &name : names) {
        if (name.size() != head.size() + 6 + tail.size() || !name.startsWith(head)
            || !name.endsWith(tail))
            continue;
        const QString chosen = name.mid(head.size(), 6);
        if (!std::all_of(chosen.cbegin(), chosen.cend(), [](QChar c) {
                return (c.unicode() >= u'a' && c.unicode() <= u'z')
                    || (c.unicode() >= u'0' && c.unicode() <= u'9');
            }))
            continue;
        // SAFE-COPY-2: a file of another user's is not taken. sweepIfFreeBytes (no age) leaves one
        // that is not regular or has another name (a hard link), and one that is held.
        const QByteArray full = QFile::encodeName(folder + QLatin1Char('/') + name);
        struct stat seen { };
        if (::lstat(full.constData(), &seen) != 0 || seen.st_uid != ::geteuid())
            continue;
        sweepIfFreeBytes(full);
    }
}

// WS-KEEP: the new version has the original's permission bits, its owner and group
// where the system allows that, and its extended attributes. An ordinary user cannot
// take another's owner and cannot write every attribute namespace: those refusals are
// the file system's, not the save's, so the copy becomes the user's own and the save
// goes on. The times are set by W-MTIME after this, being the last thing written.
void giveWhatTheOriginalHad(const QString &copyPath, const QString &original)
{
    const QByteArray copyName = QFile::encodeName(copyPath);
    const QByteArray originalName = QFile::encodeName(original);
    struct stat had { };
    if (::stat(originalName.constData(), &had) != 0)
        return;
    // The owner goes first: a change of owner by an ordinary user clears setuid and setgid,
    // so the mode, with all twelve bits, is set after it.
    if (::chown(copyName.constData(), had.st_uid, had.st_gid) != 0) {
        // The file stays the user's own; WS-KEEP says the save still succeeds.
    }
    if (::chmod(copyName.constData(), had.st_mode & 07777) != 0)
        return;

    const ssize_t listed = ::listxattr(originalName.constData(), nullptr, 0);
    if (listed <= 0)
        return;
    QByteArray names(int(listed), '\0');
    const ssize_t got = ::listxattr(originalName.constData(), names.data(), names.size());
    if (got <= 0)
        return;

    // The names come back as one buffer of zero-ended strings.
    const char *cursor = names.constData();
    const char *const end = cursor + got;
    while (cursor < end) {
        const QByteArray attribute(cursor);
        const ssize_t wanted
            = ::getxattr(originalName.constData(), attribute.constData(), nullptr, 0);
        if (wanted >= 0) {
            QByteArray value(int(wanted), '\0');
            const ssize_t bytes = ::getxattr(
                originalName.constData(), attribute.constData(), value.data(), value.size());
            if (bytes >= 0)
                (void)::setxattr(copyName.constData(), attribute.constData(), value.constData(),
                    size_t(bytes), 0);
        }
        cursor += attribute.size() + 1;
    }
}

// WS-SAME: the file is held with flock(2), exclusive, for the whole of a save. Closing the
// descriptor lets go, so every way out of the save releases it.
class FileHold {
public:
    FileHold() = default;
    FileHold(const FileHold &) = delete;
    FileHold &operator=(const FileHold &) = delete;
    ~FileHold()
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }

    // False only when another holds the file. A file that cannot be opened for it, or a file
    // system with no such locks, is not a refusal: the save goes on without.
    bool take(const QString &path)
    {
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return true;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
            ::close(fd);
            return false;
        }
        m_fd = fd;
        return true;
    }

private:
    int m_fd = -1;
};

// WS-SAME: what the system says of a file: which file it is, its size, when its contents and
// when its record were last changed.
bool sameFile(const struct stat &a, const struct stat &b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size
        && a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec
        && a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

WriteResult refusal(WriteResult::Status status, const QString &line)
{
    WriteResult result;
    result.status = status;
    result.problems = { line };
    return result;
}

}

std::optional<QList<RatingFrame>> readRatingFrames(const QString &filePath)
{
    try {
        const QByteArray name = QFile::encodeName(filePath);
        TagLib::FileRef ref(name.constData(), false);
        if (ref.isNull() || !ref.file() || !ref.file()->isValid())
            return std::nullopt;
        const TagLib::ID3v2::Tag *tag = nullptr;
        if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(ref.file())) {
            if (mpeg->hasID3v2Tag())
                tag = mpeg->ID3v2Tag();
        } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(ref.file())) {
            if (wav->hasID3v2Tag())
                tag = wav->ID3v2Tag();
        } else {
            return std::nullopt; // not of the ID3v2 family
        }
        return ratingFramesOf(tag);
    } catch (...) {
        return std::nullopt;
    }
}

bool id3v2TagHoldsNoFrame(const QString &filePath)
{
    try {
        const QByteArray name = QFile::encodeName(filePath);
        TagLib::FileRef ref(name.constData(), false);
        if (ref.isNull() || !ref.file() || !ref.file()->isValid())
            return false;
        const TagLib::ID3v2::Tag *tag = nullptr;
        if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(ref.file())) {
            if (mpeg->hasID3v2Tag())
                tag = mpeg->ID3v2Tag();
        } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(ref.file())) {
            if (wav->hasID3v2Tag())
                tag = wav->ID3v2Tag();
        }
        return tag && tag->frameList().isEmpty();
    } catch (...) {
        return false;
    }
}

std::optional<QStringList> readRatingTexts(const QString &filePath)
{
    try {
        const QByteArray name = QFile::encodeName(filePath);
        TagLib::FileRef ref(name.constData(), false);
        if (ref.isNull() || !ref.file() || !ref.file()->isValid())
            return std::nullopt;
        const TagLib::ID3v2::Tag *tag = nullptr;
        if (auto *mpeg = dynamic_cast<TagLib::MPEG::File *>(ref.file())) {
            if (mpeg->hasID3v2Tag())
                tag = mpeg->ID3v2Tag();
        } else if (auto *wav = dynamic_cast<TagLib::RIFF::WAV::File *>(ref.file())) {
            if (wav->hasID3v2Tag())
                tag = wav->ID3v2Tag();
        } else {
            return std::nullopt; // not of the ID3v2 family
        }
        QStringList found;
        if (!tag)
            return found;
        const TagLib::ID3v2::FrameList frames = tag->frameList(TagLib::ByteVector("TXXX"));
        for (const TagLib::ID3v2::Frame *frame : frames) {
            QStringList values;
            if (isRatingText(frame, &values))
                found += values;
        }
        return found;
    } catch (...) {
        return std::nullopt;
    }
}

static bool folderHasLessRoomThan(const QString &folder, qint64 size);

WriteResult writeTags(
    const QString &filePath, const TagChanges &changes, const WriteOptions &options)
{
    // RM-GUARD: a remote track's file is the server's. Asked before the path is looked at at all.
    if (remote::claimsRemote(filePath) || remote::leadsToKeptCopy(filePath)) {
        WriteResult guarded;
        guarded.status = WriteResult::Status::NotWritable;
        guarded.problems = QStringList { remote::guardWords() };
        return guarded;
    }
    // WS-SAME: the first look at the file, before it is read. stat follows a symbolic link,
    // so it is the file the path leads to.
    struct stat firstLook { };
    const bool looked = ::stat(QFile::encodeName(filePath).constData(), &firstLook) == 0;
    if (options.afterFirstLook)
        options.afterFirstLook();

    // W-STATUS: the read readTags does.
    const ReadResult read = readTags(filePath);
    WriteResult result;
    if (read.status == ReadResult::Status::NotFound) {
        result.status = WriteResult::Status::NotFound;
        return result;
    }
    if (read.status == ReadResult::Status::NotAudio) {
        result.status = WriteResult::Status::NotAudio;
        return result;
    }

    // W-INVALID: one refused entry refuses the whole change; nothing is written.
    const tags::CheckedChanges checked = tags::checkChanges(changes);
    if (!checked.problems.isEmpty()) {
        result.status = WriteResult::Status::InvalidChange;
        result.problems = checked.problems;
        return result;
    }

    // W-WHOLE-OUT: outside a put-back, a whole APEv2 tag or INFO chunk is given only as empty
    // bytes (it takes the tag out). Other bytes are refused before anything is written.
    if (!changes.putBack
        && ((changes.apeTag && !changes.apeTag->isEmpty())
            || (changes.infoChunk && !changes.infoChunk->isEmpty()))) {
        result.status = WriteResult::Status::InvalidChange;
        result.problems = QStringList { QStringLiteral(
            "a whole APEv2 tag or INFO chunk is written only by Undo") };
        return result;
    }

    // W-INVALID (2g-tags): a plain change takes out a key a field is read from only where the
    // reader shows that key in `other`. Otherwise the key is the field's home, and taking it out
    // is changing the field. A putBack change is exempt.
    if (!changes.putBack) {
        const KeyFamily family = familyOf(read.tags.format);
        QSet<QString> homes;
        for (const tags::FieldKeys &entry : tags::fieldTable()) {
            for (const QString &key : tags::readKeys(entry.field, family))
                homes.insert(key.toUpper());
        }
        // Rating has no keys in the field table: it is read from the RATING text key in every
        // family, so that key is its home too.
        homes.insert(QStringLiteral("RATING"));
        for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it) {
            const QString upper = it.key().toUpper();
            if (checked.other.value(upper, QStringList { upper }).isEmpty() && homes.contains(upper)
                && !read.tags.other.contains(upper)) {
                result.problems.append(it.key()
                    + QStringLiteral(
                        ": this key is where a field is read from; change the field instead"));
            }
        }
        // W-INVALID (2g-rating-txxx): the reader names a TXXX frame by its description alone, so
        // an other key written TXXX:NAME is never shown, and taking it out does nothing.
        if (family == KeyFamily::Id3v2) {
            const QString prefix = QStringLiteral("TXXX:");
            for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it) {
                const QString upper = it.key().toUpper();
                if (upper.startsWith(prefix) && checked.other.value(upper).isEmpty()
                    && !read.tags.other.contains(upper)) {
                    result.problems.append(it.key()
                        + QStringLiteral(": an other key is named without TXXX: (here, ")
                        + it.key().mid(prefix.size()) + QLatin1Char(')'));
                }
            }
        }
        if (!result.problems.isEmpty()) {
            result.status = WriteResult::Status::InvalidChange;
            return result;
        }
    }

    // W-UNCHANGED: when the file already says this, it is not opened for writing.
    const TrackTags after = tags::applyTo(read.tags, checked, changes.pictures);
    // W-UNCHANGED, "the frames whole": the same stars from other frames is a change.
    // A file with no ID3v2 family has no frames to differ: the list means nothing for it.
    bool framesAsAre = true;
    if (changes.ratingFrames) {
        const std::optional<QList<RatingFrame>> have = readRatingFrames(filePath);
        framesAsAre = !have || *have == *changes.ratingFrames;
    }
    // W-UNCHANGED, UN-RAW 4: the same values over other entries is a change.
    const bool byEntries = changes.putBack && !changes.entries.isEmpty();
    bool entriesAsAre = true;
    if (byEntries) {
        const std::optional<tags::StorageEntries> have
            = tags::readStorageEntries(filePath, changes.entries.keys());
        entriesAsAre = !have || tags::sameStorageEntries(*have, changes.entries);
    }
    // W-UNCHANGED, UN-WHOLE-TAG: a file whose APEv2 tag or INFO chunk is not the kept one is a
    // change, though the reader shows the same. A kept tag means nothing for another kind of file.
    bool wholeAsAre = true;
    // W-WHOLE-OUT round 3: outside a put-back, when the change does not set `pictures`, an MP3's
    // APEv2 tag is not taken out whole but made again with only its picture items. Where its
    // items cannot be read it is not taken out at all.
    QByteArray apeWanted = changes.apeTag.value_or(QByteArray());
    bool apeUnreadable = false;
    QString apeNotKept;
    if (changes.apeTag && changes.apeTag->isEmpty() && !changes.putBack
        && read.tags.format == QLatin1String("mp3")) {
        const tags::KeptWhole now = tags::keepApeTag(filePath);
        if (!now.ok) {
            // W-WHOLE-OUT round 4: a tag the keep cannot place is not taken out, with the pictures
            // or without them (review of round 4), and the words say why, as Undo's keep does.
            apeUnreadable = true;
            apeNotKept = now.problem;
        } else if (!changes.pictures) {
            const std::optional<QByteArray> only = tags::apePicturesOnly(now.bytes);
            if (only)
                apeWanted = *only;
            else
                apeUnreadable = true;
        }
    }
    // W-WHOLE-OUT: empty bytes count the same way outside a put-back.
    if (changes.apeTag && read.tags.format == QLatin1String("mp3"))
        wholeAsAre = !apeUnreadable && tags::apeTagIs(filePath, apeWanted);
    if (changes.infoChunk && read.tags.format == QLatin1String("wav")) {
        // W-WHOLE-OUT: outside a put-back, an INFO chunk the walk cannot see whole (one that runs
        // past the end of the file) is still there: judged as Undo's keep judges it.
        const tags::KeptWhole left
            = changes.putBack ? tags::KeptWhole { } : tags::keepInfoChunk(filePath);
        wholeAsAre = wholeAsAre
            && (changes.putBack
                    ? tags::infoChunkIs(filePath, *changes.infoChunk, changes.infoBefore)
                    : left.ok && left.bytes.isEmpty());
    }
    // W-UNCHANGED, w02: a put-back is not unchanged while an ID3v2 tag the file did not have is
    // there.
    const bool mp3OrWav
        = read.tags.format == QLatin1String("mp3") || read.tags.format == QLatin1String("wav");
    if (changes.putBack && changes.noId3v2 && mp3OrWav && tags::id3v2MayBeIn(filePath))
        wholeAsAre = false;
    if (tags::sameTags(read.tags, after) && framesAsAre && entriesAsAre && wholeAsAre) {
        result.status = WriteResult::Status::Unchanged;
        return result;
    }

    // WS-LINK: a file with more than one name is not saved; a save would replace one name
    // and leave the others with the old version. A file that could not be looked at is not
    // saved either.
    if (!looked) {
        result.status = WriteResult::Status::Failed;
        return result;
    }
    if (firstLook.st_nlink > 1) {
        return refusal(WriteResult::Status::HardLinked,
            QStringLiteral("the file has %1 names (hard links), and linuxBee does not change the "
                           "tags of such a file; to tag it here, make it a file of its own "
                           "first: cp -p FILE FILE.new && mv FILE.new FILE")
                .arg(qlonglong(firstLook.st_nlink)));
    }

    // WS-REFUSED: the file itself may not be written, though replacing it would be
    // possible: a file marked read-only is to be left alone.
    if (!QFileInfo(filePath).isWritable()) {
        result.status = WriteResult::Status::NotWritable;
        return result;
    }

    // WS-LINK: the file the path leads to is the one saved, in its own folder.
    const QString target = QFileInfo(filePath).canonicalFilePath();
    if (target.isEmpty()) {
        result.status = WriteResult::Status::Failed;
        return result;
    }
    const QFileInfo targetInfo(target);
    const QString folder = targetInfo.absolutePath();

    // WS-REFUSED: and so is a file whose folder takes no new file. The check is here,
    // before the copy, so that refusing creates nothing at all.
    if (!QFileInfo(folder).isWritable()) {
        result.status = WriteResult::Status::NotWritable;
        return result;
    }

    // WS-SAME: for the whole of the save the file is held; a save that finds it held does not
    // wait. The hold ends with this function, however it ends.
    FileHold hold;
    if (!hold.take(target)) {
        return refusal(WriteResult::Status::ChangedOnDisk,
            QStringLiteral("another save of this file is under way; nothing was written, try "
                           "again"));
    }

    const QDateTime modified = targetInfo.lastModified();

    // WS-ORDER 1, WS-KILLED: clear up after a save of this file that died half-way,
    // so the copy made below is the only new file in the folder.
    clearLeftovers(folder, targetInfo.fileName());

    // WS-ORDER 2, WS-NAME: a whole new version of the file beside the original.
    QString copyPath;
    do
        copyPath = folder + QLatin1Char('/') + scratchName(targetInfo.fileName());
    while (QFile::exists(copyPath));
    const QString copyWords = tags::copyToNewFile(target, copyPath, tags::saveCopyIo());
    if (!copyWords.isEmpty()) {
        // LOCK-WHOLE, WS-ORDER 2, WS-COPY: nothing is removed here. copyToNewFile makes the copy
        // exclusively and takes away its own file on every failure, checked by device and inode;
        // whatever stands at the name after a failed copy was put there by another program (the
        // review of LOCK-WHOLE).
        result.status = WriteResult::Status::Failed;
        // SAFE-COPY-2: the copy's own words, or the disk is full where the folder has less room.
        result.problems = QStringList(QStringLiteral("the copy for the save could not be made: ")
            + (folderHasLessRoomThan(folder, targetInfo.size()) ? QStringLiteral("the disk is full")
                                                                : copyWords));
        return result;
    }
    // NM-SCRATCH-HOLD, WS-KILLED: the copy is held from here until it replaces the original or is
    // removed (the gap between making it and holding it is named in the spec and left).
    ScratchHold copyHold;
    if (!copyHold.take(copyPath, true)) {
        QFile::remove(copyPath);
        result.status = WriteResult::Status::Failed;
        return result;
    }
    // Only the file made here is removed; a stranger now at the copy's name is not ours.
    const auto dropCopy = [&]() {
        if (copyHold.isAt(copyPath))
            QFile::remove(copyPath);
    };

    // WS-ORDER 3: the changes are saved into the copy. Nothing of the original is
    // opened for writing, so until step 6 it is byte for byte what it was.
    bool saved = false;
    bool wroteV23 = false;
    QStringList hiddenReplaced;
    QStringList unholdable;
    try {
        saved = saveChanges(copyPath, read.tags, checked, after, options,
            changes.pictures.has_value(), changes.ratingFrames,
            byEntries ? changes.entries : tags::StorageEntries(), changes.putBack, wroteV23,
            hiddenReplaced, unholdable);
    } catch (...) {
        // writeTags never throws; a tag library failure is Failed.
        saved = false;
    }
    if (!saved) {
        dropCopy();
        // W-RAW: the copy was not touched; the original is as it was.
        if (!hiddenReplaced.isEmpty()) {
            result.status = WriteResult::Status::InvalidChange;
            for (const QString &name : std::as_const(hiddenReplaced)) {
                result.problems.append(
                    QStringLiteral("a hidden item named %1 would be replaced").arg(name));
            }
            return result;
        }
        // W-FREEFORM-ANY: a key no MPEG-4 item can hold refuses the change, named as it was given.
        if (!unholdable.isEmpty()) {
            result.status = WriteResult::Status::InvalidChange;
            for (const QString &name : std::as_const(unholdable)) {
                QString given = name;
                for (auto it = changes.other.cbegin(); it != changes.other.cend(); ++it) {
                    if (it.key().toUpper() == name) {
                        given = it.key();
                        break;
                    }
                }
                result.problems.append(
                    given + QStringLiteral(": an MPEG-4 file cannot hold this key"));
            }
            return result;
        }
        result.status = WriteResult::Status::Failed;
        return result;
    }

    // UN-WHOLE-TAG: on the copy, before it is synced and swapped, the APEv2 tag or the INFO chunk
    // becomes exactly the kept bytes. Where that cannot be done the copy goes and the original is
    // as it was.
    const bool wholeAsked = (changes.apeTag && read.tags.format == QLatin1String("mp3"))
        || (changes.infoChunk && read.tags.format == QLatin1String("wav"));
    if (changes.putBack || wholeAsked) {
        QString problem;
        if (changes.apeTag && read.tags.format == QLatin1String("mp3")) {
            if (!apeNotKept.isEmpty())
                problem = QStringLiteral("the APEv2 tag could not be kept: ") + apeNotKept;
            else if (apeUnreadable)
                problem = QStringLiteral("the items of the APEv2 tag could not be read");
            else
                problem = tags::putApeTag(copyPath, apeWanted);
        }
        if (problem.isEmpty() && changes.infoChunk && read.tags.format == QLatin1String("wav"))
            problem = tags::putInfoChunk(copyPath, *changes.infoChunk, changes.infoBefore);
        // W-WHOLE-OUT: outside a put-back, the tag is out only when the copy holds none, as Undo's
        // keep sees it (an INFO chunk that runs past the end is still one).
        if (problem.isEmpty() && !changes.putBack) {
            const tags::KeptWhole left = read.tags.format == QLatin1String("mp3")
                ? tags::keepApeTag(copyPath)
                : tags::keepInfoChunk(copyPath);
            const bool apeOut = read.tags.format == QLatin1String("mp3");
            const QByteArray wanted = apeOut ? apeWanted : QByteArray();
            if (!left.ok)
                problem = left.problem;
            else if (left.bytes != wanted)
                problem = QStringLiteral("one is still in the copy");
            else if (apeOut && !wanted.isEmpty() && tags::apeTagStandsBehindTheLast(copyPath))
                problem = QStringLiteral("a second APEv2 tag is still in the copy");
        }
        // W-WHOLE-OUT: outside a put-back, the words say the tag could not be taken out.
        if (!problem.isEmpty() && !changes.putBack)
            problem
                = QStringLiteral("the APEv2 tag or INFO chunk could not be taken out: ") + problem;
        // w02: the file had no ID3v2 tag, so the one the change made goes, after the kept tag is
        // back and the RIFF size is set.
        if (problem.isEmpty() && changes.putBack && changes.noId3v2 && mp3OrWav)
            problem = tags::takeOutId3v2(copyPath);
        if (!problem.isEmpty()) {
            dropCopy();
            return refusal(WriteResult::Status::Failed, problem);
        }
    }

    // W-ID3VER, not kept: only an ID3v2.3 tag is read again, once, before the copy replaces
    // the original. The lines go into the result only when the save ends Ok.
    QStringList notKept;
    if (wroteV23)
        notKept = whatIsNotKept(copyPath, after);

    // WS-KEEP: the copy takes what the original had: permission bits, owner where
    // the system allows, extended attributes.
    giveWhatTheOriginalHad(copyPath, target);

    // W-MTIME: with keepModificationTime the copy gets the original's time, and the
    // time goes on last, so nothing written afterwards moves it. Without it the copy
    // keeps the time of the save.
    if (options.keepModificationTime) {
        QFile copy(copyPath);
        if (copy.open(QIODevice::ReadOnly))
            copy.setFileTime(modified, QFileDevice::FileModificationTime);
    }

    // WS-ORDER 4: the copy's contents are forced to the disk before the swap. WS-SYNC:
    // when that fails the copy goes, the original stays, and the hook is not called.
    if (!syncToDisk(copyPath, false)) {
        dropCopy();
        result.status = WriteResult::Status::Failed;
        return result;
    }

    // WS-HOOK: the last moment to stop a save, with both versions complete.
    if (options.beforeReplace && !options.beforeReplace(copyPath)) {
        dropCopy();
        result.status = WriteResult::Status::Failed;
        return result;
    }

    // WS-SAME: the second look, immediately before the swap and after the hook. The file that
    // is replaced is the file that was read: if it is gone, or anything the system says of it
    // differs from the first look, the copy goes and the other program's change stays.
    // The copy must still be the file this save made and holds, or nothing is replaced.
    if (!copyHold.isAt(copyPath)) {
        return refusal(WriteResult::Status::ChangedOnDisk,
            QStringLiteral("the copy made for the save was replaced by another program; nothing "
                           "was written, try again"));
    }
    struct stat secondLook { };
    if (::stat(QFile::encodeName(target).constData(), &secondLook) != 0
        || !sameFile(firstLook, secondLook)) {
        dropCopy();
        return refusal(WriteResult::Status::ChangedOnDisk,
            QStringLiteral("the file was changed by another program while it was being saved; "
                           "nothing was written, try again"));
    }

    // WS-ORDER 6: rename(2) puts the copy in the original's place in one step, so
    // the path never holds half a file. Then the folder's entries are forced too.
    if (::rename(QFile::encodeName(copyPath).constData(), QFile::encodeName(target).constData())
        != 0) {
        dropCopy();
        result.status = WriteResult::Status::Failed;
        return result;
    }
    copyHold.release(); // renamed: it is the file now
    // WS-SYNC: the new version is already in place, so a folder that cannot be forced
    // is reported as Failed and nothing is removed or renamed.
    if (!syncToDisk(folder, true)) {
        result.status = WriteResult::Status::Failed;
        return result;
    }

    result.status = WriteResult::Status::Ok;
    result.notKept = notKept;
    return result;
}

// UN-WHOLE-TAG round 6: whether the folder has less room than `size` bytes. False when that could
// not be asked: the words say "the disk is full" only where it was seen.
static bool folderHasLessRoomThan(const QString &folder, qint64 size)
{
    struct statvfs disk { };
    if (::statvfs(QFile::encodeName(folder).constData(), &disk) != 0)
        return false;
    return qint64(disk.f_bavail) * qint64(disk.f_frsize) < size;
}

// UN-WHOLE-TAG round 5. The spare is made like the save's own copy (WS-NAME, held while it is
// ours), so a crash leaves a leftover the start sweep knows. It is taken out by `removeIfFree`
// once the nested save has put its own file at the name: that call removes only a plain file it can
// hold and that the name still names.
QString tryThePutBack(const QString &copy, const QString &original, const TagChanges &putBack,
    const QMap<QString, QStringList> &fieldsBefore, const QByteArray &kept)
{
    QString spare;
    ScratchHold hold;
    // Declared after the hold, so it runs before the hold is gone: on every way out, the spare
    // goes.
    struct Remover {
        QString &spare;
        ScratchHold &hold;
        ~Remover()
        {
            if (spare.isEmpty())
                return;
            hold.release();
            removeIfFree(spare);
        }
    } remover { spare, hold };
    try {
        const QString folder = QFileInfo(copy).absolutePath();
        const QString fileName = QFileInfo(original).fileName();
        int tries = 0;
        do
            spare = folder + QLatin1Char('/') + scratchName(fileName);
        while (QFile::exists(spare) && ++tries < 100);
        if (QFile::exists(spare)) {
            spare.clear();
            return QStringLiteral("no free name was left for the copy to try Undo on");
        }
        if (!tags::copyToNewFile(copy, spare, tags::saveCopyIo()).isEmpty()) {
            spare.clear(); // not made here, so not removed here
            return QStringLiteral("the copy to try Undo on could not be made")
                + (folderHasLessRoomThan(folder, QFileInfo(copy).size())
                        ? QStringLiteral(": the disk is full")
                        : QString());
        }
        if (!hold.take(spare, true)) {
            QFile::remove(spare);
            spare.clear();
            return QStringLiteral("the copy to try Undo on could not be held");
        }
        // The save below holds its file with a lock of its own: this one lets go, and the file
        // stays open so that it can still be told from another.
        hold.unlock();
        const WriteResult wrote = writeTags(spare, putBack);
        if (!wrote.ok()) {
            return QStringLiteral("Undo could not give the file back")
                + (wrote.problems.isEmpty() ? QString()
                                            : QStringLiteral(" (")
                            + wrote.problems.join(QStringLiteral("; ")) + QLatin1Char(')'))
                + (folderHasLessRoomThan(folder, QFileInfo(copy).size())
                        ? QStringLiteral(": the disk is full")
                        : QString());
        }
        ReadOptions options;
        options.pictures = false;
        options.pictureData = false;
        const ReadResult shown = readTags(spare, options);
        if (shown.status != ReadResult::Status::Ok)
            return QStringLiteral("the file Undo gives back could not be read");
        if (shown.tags.fields != fieldsBefore)
            return QStringLiteral("Undo would not show the fields the file showed before");
        const QString lost = tags::lostOutsideTheTags(original, spare, kept);
        if (!lost.isEmpty())
            return QStringLiteral("Undo would not give back all that is outside the tags: ") + lost;
        return QString();
    } catch (...) {
        return QStringLiteral("Undo could not be tried");
    }
}

}
