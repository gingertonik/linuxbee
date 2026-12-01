#include "mp4raw.h"

#include <mutex>
#include <vector>

#include <fileref.h>
#include <mp4atom.h>
#include <mp4file.h>
#include <mp4item.h>
#include <mp4itemfactory.h>
#include <tfilestream.h>
#include <tiostream.h>
#include <tbytevector.h>
#include <tbytevectorlist.h>
#include <tstring.h>

namespace linuxbee::tags {

namespace {

using TagLib::ByteVector;
using TagLib::ByteVectorList;

// Whether `bytes` is text the tag library can hold as a string without loss: UTF-8 with no zero.
bool isPlainText(const ByteVector &bytes)
{
    const auto size = bytes.size();
    unsigned i = 0;
    while (i < size) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        unsigned more = 0;
        unsigned minimum = 0;
        unsigned code = 0;
        if (c == 0)
            return false;
        if (c < 0x80) {
            ++i;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            more = 1;
            minimum = 0x80;
            code = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            more = 2;
            minimum = 0x800;
            code = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            more = 3;
            minimum = 0x10000;
            code = c & 0x07;
        } else {
            return false;
        }
        if (i + more >= size)
            return false;
        for (unsigned k = 1; k <= more; ++k) {
            const unsigned char next = static_cast<unsigned char>(bytes[i + k]);
            if ((next & 0xC0) != 0x80)
                return false;
            code = (code << 6) | (next & 0x3F);
        }
        if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            return false;
        i += more + 1;
    }
    return true;
}

ByteVector be32(unsigned value)
{
    return ByteVector::fromUInt(value);
}

ByteVector atom(const char *name, const ByteVector &payload)
{
    return be32(static_cast<unsigned>(payload.size()) + 8) + ByteVector(name, 4) + payload;
}

// The `data` atoms of a freeform item's bytes, as (data type, bytes) pairs, in order.
struct DataAtom {
    unsigned type;
    ByteVector bytes;
};

std::vector<DataAtom> dataAtomsOf(const ByteVector &data)
{
    std::vector<DataAtom> out;
    unsigned pos = 0;
    while (pos + 8 <= data.size()) {
        const unsigned length = data.toUInt(pos);
        if (length < 8 || pos + length > data.size())
            break;
        if (data.containsAt("data", pos + 4) && length >= 16) {
            const unsigned type = data.toUInt(pos + 8) & 0xFFFFFF;
            out.push_back({ type, data.mid(pos + 16, length - 16) });
        }
        pos += length;
    }
    return out;
}

class RawKeepingFactory : public TagLib::MP4::ItemFactory {
public:
    RawKeepingFactory() = default;

    // A freeform item marked as text whose bytes are not plain text is kept as its bytes: a
    // byte vector list that carries the text data type, which no item the library makes has.
    std::pair<TagLib::String, TagLib::MP4::Item> parseItem(
        const TagLib::MP4::Atom *atom, const ByteVector &data) const override
    {
        auto made = TagLib::MP4::ItemFactory::parseItem(atom, data);
        if (atom->name() != "----")
            return made;
        const auto atoms = dataAtomsOf(data);
        bool raw = false;
        for (const DataAtom &one : atoms) {
            if (one.type == TagLib::MP4::TypeUTF8 && !isPlainText(one.bytes))
                raw = true;
        }
        if (!raw || made.first.isEmpty())
            return made;
        ByteVectorList kept;
        for (const DataAtom &one : atoms) {
            if (one.type == TagLib::MP4::TypeUTF8)
                kept.append(one.bytes);
        }
        TagLib::MP4::Item item(kept);
        item.setAtomDataType(TagLib::MP4::TypeUTF8);
        return { made.first, item };
    }

    ByteVector renderItem(
        const TagLib::String &itemName, const TagLib::MP4::Item &item) const override
    {
        if (!itemName.startsWith("----:") || item.type() != TagLib::MP4::Item::Type::ByteVectorList
            || item.atomDataType() != TagLib::MP4::TypeUTF8)
            return TagLib::MP4::ItemFactory::renderItem(itemName, item);
        const ByteVector full = itemName.data(TagLib::String::UTF8);
        const int second = full.find(':', 5);
        if (second < 0)
            return { };
        ByteVector out = atom("mean", be32(0) + full.mid(5, static_cast<unsigned>(second) - 5));
        out.append(atom("name", be32(0) + full.mid(static_cast<unsigned>(second) + 1)));
        for (const ByteVector &bytes : item.toByteVectorList())
            out.append(atom("data", be32(TagLib::MP4::TypeUTF8) + be32(0) + bytes));
        return atom("----", out);
    }
};

const RawKeepingFactory &factory()
{
    static const RawKeepingFactory instance;
    return instance;
}

class RawKeepingResolver : public TagLib::FileRef::StreamTypeResolver {
public:
    TagLib::File *createFile(TagLib::FileName name, bool readProperties,
        TagLib::AudioProperties::ReadStyle style) const override
    {
        {
            TagLib::FileStream probe(name, true);
            if (!probe.isOpen() || !TagLib::MP4::File::isSupported(&probe))
                return nullptr;
        }
        return new TagLib::MP4::File(
            name, readProperties, style, const_cast<RawKeepingFactory *>(&factory()));
    }

    TagLib::File *createFileFromStream(TagLib::IOStream *stream, bool readProperties,
        TagLib::AudioProperties::ReadStyle style) const override
    {
        if (!TagLib::MP4::File::isSupported(stream))
            return nullptr;
        return new TagLib::MP4::File(
            stream, readProperties, style, const_cast<RawKeepingFactory *>(&factory()));
    }
};

} // namespace

void keepRawFreeformItems()
{
    static std::once_flag once;
    // The tag library keeps the resolver for the life of the program.
    std::call_once(once, [] { TagLib::FileRef::addFileTypeResolver(new RawKeepingResolver); });
}

} // namespace linuxbee::tags
