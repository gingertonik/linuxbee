#include "common.h"
#include "tagtools.h"

namespace linuxbee {

namespace {

using tagtools::canonicalField;
using tagtools::setIfChanged;

}

// G-REMOVE. `fields` names catalogue fields (case ignored) and other keys
// (matched exactly). allTags removes every field and other key that has a value.
TagChanges removeTags(const TrackTags &tags, const RemoveOptions &options)
{
    TagChanges changes;
    if (options.allTags) {
        // G-REMOVE, D74: an ID3v2 tag also loses every POPM frame, even one that only counts plays.
        for (const QString &type : tags.tagTypes) {
            if (type.startsWith(QLatin1String("ID3v2"))) {
                changes.ratingFrames = QList<RatingFrame>();
                break;
            }
        }
        for (auto it = tags.fields.cbegin(); it != tags.fields.cend(); ++it) {
            if (!it.value().isEmpty())
                changes.fields.insert(it.key(), QStringList());
        }
        for (auto it = tags.other.cbegin(); it != tags.other.cend(); ++it) {
            if (!it.value().isEmpty())
                changes.other.insert(it.key(), QStringList());
        }
        // G-REMOVE, REMOVE-WHOLE: the whole APEv2 tag of an MP3 and the whole INFO chunk of a WAV
        // go too. `tagTypes` is asked, not the file.
        if (tags.format == QLatin1String("mp3") && tags.tagTypes.contains(QStringLiteral("APEv2")))
            changes.apeTag = QByteArray();
        if (tags.format == QLatin1String("wav")
            && tags.tagTypes.contains(QStringLiteral("RIFF Info")))
            changes.infoChunk = QByteArray();
    }
    for (const QString &name : options.fields) {
        const QString field = canonicalField(name);
        if (!field.isEmpty()) {
            if (!tags.fields.value(field).isEmpty())
                changes.fields.insert(field, QStringList());
        } else if (!tags.other.value(name).isEmpty()) {
            changes.other.insert(name, QStringList());
        }
    }
    if (options.removePictures && !tags.pictures.isEmpty())
        changes.pictures = QList<Picture>();
    return changes;
}

// G-RENUMBER: one result per track, in the order given. Track Count is
// written as the number of tracks, without padding. A negative start or
// digits, or more than nine digits, gives no results at all.
QList<TagChanges> renumberTracks(const QList<TrackTags> &tracks, const RenumberOptions &options)
{
    QList<TagChanges> results;
    if (options.start < 0 || options.digits < 0 || options.digits > 9)
        return results;

    const QString total = QString::number(int(tracks.size()));
    for (qsizetype i = 0; i < tracks.size(); ++i) {
        // G-RENUMBER: an M4A file stores a number and cannot hold padding.
        const int digits = tracks.at(i).format == QLatin1String("m4a") ? 0 : options.digits;
        const QString number = QString::number(qint64(options.start) + qint64(i))
                                   .rightJustified(digits, QLatin1Char('0'));
        TagChanges changes;
        setIfChanged(&changes, tracks.at(i), QStringLiteral("Track#"), { number });
        if (options.writeTotal)
            setIfChanged(&changes, tracks.at(i), QStringLiteral("Track Count"), { total });
        results.append(changes);
    }
    return results;
}

// G-COPY: `to` takes the values of `from`; a `from` with none clears `to`.
TagChanges copyTag(const TrackTags &tags, const QString &from, const QString &to)
{
    TagChanges changes;
    const QString source = canonicalField(from);
    const QString target = canonicalField(to);
    if (source.isEmpty() || target.isEmpty() || source == target)
        return changes;
    setIfChanged(&changes, tags, target, tags.fields.value(source));
    return changes;
}

// G-COPY: exchanges the values of two fields.
TagChanges swapTags(const TrackTags &tags, const QString &a, const QString &b)
{
    TagChanges changes;
    const QString first = canonicalField(a);
    const QString second = canonicalField(b);
    if (first.isEmpty() || second.isEmpty() || first == second)
        return changes;
    setIfChanged(&changes, tags, first, tags.fields.value(second));
    setIfChanged(&changes, tags, second, tags.fields.value(first));
    return changes;
}

}
