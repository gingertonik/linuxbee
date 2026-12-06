#include "tracklist/tracklistmodel_p.h"

#include <QSettings>
#include <QTimer>
#include <QScopeGuard>

#include <algorithm>

// Contract: docs/spec/track-list.md (T-MODEL). Sorting and filtering are in tracklistorder.cpp.
namespace linuxbee::ui {

namespace {

// Numbers, durations and sizes line up on the right; text on the left. Both
// are vertically centred.
int alignmentFor(const QString &field)
{
    const FieldKind kind = fieldKind(field);
    Qt::Alignment alignment = kind == FieldKind::Text ? Qt::AlignLeft : Qt::AlignRight;
    alignment |= Qt::AlignVCenter;
    return alignment.toInt();
}

}

TrackListModel::TrackListModel(QObject *parent)
    : QAbstractTableModel(parent)
    , d(new Private)
{
    d->columns = defaultColumns();
    d->setSortFields(defaultSort());
    d->timer = new QTimer(this);
    d->timer->setInterval(0);
    connect(d->timer, &QTimer::timeout, this, [this]() {
        if (!d->prepareSome())
            return;
        // T-MODEL "Accents": every track is folded the new way; the rows follow, folding nothing.
        beginResetModel();
        d->refilter();
        endResetModel();
        emit summaryChanged();
    });
    // T-REUSE "Search values", round 2: one list of let-go values is freed for each pass.
    d->freeTimer = new QTimer(this);
    d->freeTimer->setInterval(0);
    connect(d->freeTimer, &QTimer::timeout, this, [this]() {
        // T-REUSE round 3: inside the quiet window after a key nothing is freed; wait out the rest.
        // T-REUSE round 4: unless the hold must end (too many waiting, or put off for kHoldMaxMs).
        if (const int left = d->quietLeft(); left > 0 && !d->waiting.isEmpty() && !d->mustFree()) {
            if (!d->holdSince.isValid())
                d->holdSince.start();
            const int holdLeft = std::max(0, Private::kHoldMaxMs - int(d->holdSince.elapsed()));
            d->freeTimer->start(std::min(left, holdLeft));
            return;
        }
        d->freeTimer->setInterval(0);
        if (!d->waiting.isEmpty() && d->freeSlice(d->waiting.first())) {
            d->waiting.removeFirst();
            d->holdSince.invalidate();
        }
        if (d->waiting.isEmpty())
            d->freeTimer->stop();
    });
}

bool TrackListModel::Private::freeSlice(Kept &k)
{
    // A list somebody else still holds is let go whole: shrinking it would copy it first.
    if (!k.list.isDetached())
        k.list = QList<LibraryTrack>();
    k.list.resize(std::max<qsizetype>(0, k.list.size() - kSlice));
    k.keys.resize(std::max<qsizetype>(0, k.keys.size() - kSlice));
    k.searches.resize(std::max<qsizetype>(0, k.searches.size() - kSlice));
    if (k.list.isEmpty() && k.keys.isEmpty() && k.searches.isEmpty()) {
        k.order.clear();
        return true;
    }
    return false;
}

void TrackListModel::Private::putAside(Kept &k)
{
    waiting.append(std::move(k));
    if (mustFree()) {
        freeTimer->start(0);
    } else if (!freeTimer->isActive()) {
        const int left = quietLeft();
        if (left > 0)
            freeTimer->start(left);
        else
            freeTimer->start();
    }
}

void TrackListModel::Private::enqueue(int slot)
{
    todo.append(slot);
    if (!timer->isActive())
        timer->start();
}

bool TrackListModel::Private::prepareSome()
{
    const QStringList &fields = options.fields;
    int done = 0;
    while (todoAt < todo.size() && done < kPiece) {
        const int slot = todo.at(todoAt++);
        if (slot >= held.size() || !held.at(slot).live)
            continue;
        Entry &entry = held[slot];
        if (madeFor(entry.cache, fields))
            continue;
        prepareSearch(LibraryFieldSource(entry.track), options, &entry.cache);
        ++done;
    }
    if (todoAt >= todo.size()) {
        todo.clear();
        todoAt = 0;
        timer->stop();
        if (refilterPending) {
            refilterPending = false;
            return !filter.isEmpty();
        }
    }
    return false;
}

bool TrackListModel::Private::allPrepared() const
{
    const QStringList &fields = options.fields;
    for (qsizetype i = todoAt; i < todo.size(); ++i) {
        const int slot = todo.at(i);
        if (slot < held.size() && held.at(slot).live && !madeFor(held.at(slot).cache, fields))
            return false;
    }
    return true;
}

qint64 TrackListModel::keysPrepared() const
{
    return d->keysPrepared;
}

int TrackListModel::keptLists() const
{
    return int(d->kept.size());
}

void TrackListModel::letGoUnheld()
{
    // Only a list nobody else holds goes; its kept entry (the tracks, keys, order and values) is
    // moved aside and freed on a later turn.
    for (qsizetype i = d->kept.size() - 1; i >= 0; --i) {
        if (d->kept.at(i).list.isDetached()) {
            d->putAside(d->kept[i]);
            d->kept.removeAt(i);
        }
    }
}

int TrackListModel::searchListsWaitingToGo() const
{
    return int(d->waiting.size());
}

qsizetype TrackListModel::tracksWaitingToGo() const
{
    qsizetype held = 0;
    for (const Private::Kept &k : std::as_const(d->waiting))
        held += std::max({ k.list.size(), k.keys.size(), k.searches.size() });
    return held;
}

bool TrackListModel::searchPrepared() const
{
    return d->allPrepared();
}

TrackListModel::~TrackListModel()
{
    delete d;
}

QStringList TrackListModel::defaultColumns()
{
    return { QStringLiteral("Track#"), QStringLiteral("Title"), QStringLiteral("Artist"),
        QStringLiteral("Album"), QStringLiteral("Year"), QStringLiteral("Genre"),
        QStringLiteral("Rating"), QStringLiteral("Time") };
}

QStringList TrackListModel::defaultSort()
{
    return { QStringLiteral("Album Artist"), QStringLiteral("Album"), QStringLiteral("Disc#"),
        QStringLiteral("Track#"), QStringLiteral("Title") };
}

QStringList TrackListModel::columns() const
{
    return d->columns;
}

bool TrackListModel::setColumns(const QStringList &fieldNames)
{
    if (fieldNames.isEmpty())
        return false;
    QStringList cleaned;
    for (const QString &name : fieldNames) {
        const QString trimmed = name.trimmed();
        if (trimmed.isEmpty())
            return false;
        for (const QString &seen : std::as_const(cleaned)) {
            if (seen.compare(trimmed, Qt::CaseInsensitive) == 0)
                return false;
        }
        cleaned.append(trimmed);
    }
    beginResetModel();
    d->columns = cleaned;
    endResetModel();
    return true;
}

QStringList TrackListModel::sortFields() const
{
    return d->sortFields;
}

void TrackListModel::setSortFields(const QStringList &fields)
{
    if (fields == d->sortFields)
        return;
    beginResetModel();
    d->setSortFields(fields);
    d->reorder();
    endResetModel();
}

bool TrackListModel::givenOrder() const
{
    return d->givenOrder;
}

void TrackListModel::setGivenOrder(bool on)
{
    // T-GIVEN: every track has kept its place in the order given (put()
    // replaces in place and appends), so showing it again is a reorder. Not
    // stored; load() leaves it.
    if (on == d->givenOrder)
        return;
    beginResetModel();
    d->givenOrder = on;
    d->reorder();
    endResetModel();
}

void TrackListModel::setTracks(const QList<LibraryTrack> &tracks)
{
    if (tracks.isEmpty() && d->slotOf.isEmpty())
        return;
    // T-REUSE "Search values": what was made for the list on show goes with its kept entries.
    if (d->shownUnchanged && d->shownData) {
        for (Private::Kept &k : d->kept) {
            if (k.list.constData() != d->shownData || k.list.size() != d->shownSize
                || k.keys.size() != d->held.size())
                continue;
            // Only what "Prepared ahead" made (the joined value, with the way and the fields it was
            // made for) is kept, not the per-field folds: a field-qualified term folds its field
            // again when asked, as on a first visit. One string a track, not one entry a field.
            k.searches.clear();
            k.searches.reserve(d->held.size());
            k.allMade = true;
            k.madeFields = d->options.fields;
            k.madeHeedingAccents = !d->options.ignoreAccents;
            for (const Private::Entry &entry : std::as_const(d->held)) {
                if (entry.live && !d->madeFor(entry.cache, d->options.fields))
                    k.allMade = false;
                SearchCache made;
                made.accentsHeeded = entry.cache.accentsHeeded;
                made.joinedMade = entry.cache.joinedMade;
                made.joinedFor = entry.cache.joinedFor;
                made.joined = entry.cache.joined;
                k.searches.append(std::move(made));
            }
        }
    }
    d->shownData = nullptr;
    d->shownSize = 0;
    d->shownUnchanged = false;
    beginResetModel();
    d->held.clear();
    d->freeSlots.clear();
    d->slotOf.clear();
    d->order.clear();
    d->shown.clear();
    d->nextSeq = 0;
    d->todo.clear();
    d->todoAt = 0;
    d->timer->stop();
    d->refilterPending = false; // reorder() below works the rows out the way now in force
    for (const LibraryTrack &track : tracks)
        d->put(track, false);
    // T-REUSE: the very same list (same data, same size) under the same sort: take the keys and
    // the order kept; only the filter is applied again.
    int match = -1;
    for (int i = 0; i < d->kept.size() && !tracks.isEmpty(); ++i) {
        const Private::Kept &k = d->kept.at(i);
        if (k.list.constData() == tracks.constData() && k.list.size() == tracks.size()
            && k.sortFields == d->sortFields && k.givenOrder == d->givenOrder
            && k.keys.size() == d->held.size() && k.order.size() == d->slotOf.size()) {
            match = i;
            break;
        }
    }
    bool allMade = false; // T-REUSE round 3: every value comes back made: nothing is queued
    if (match >= 0) {
        d->kept.move(match, 0);
        const Private::Kept &k = d->kept.first();
        allMade = k.allMade && k.searches.size() == d->held.size()
            && k.madeFields == d->options.fields
            && k.madeHeedingAccents == !d->options.ignoreAccents;
        for (int slot = 0; slot < d->held.size(); ++slot)
            d->held[slot].keys = k.keys.at(slot);
        if (k.searches.size() == d->held.size()) {
            for (int slot = 0; slot < d->held.size(); ++slot)
                d->held[slot].cache = k.searches.at(slot);
        }
        d->order = k.order;
        d->refilter();
    } else {
        d->reorder();
        if (!tracks.isEmpty()) {
            Private::Kept k;
            k.list = tracks;
            k.sortFields = d->sortFields;
            k.givenOrder = d->givenOrder;
            k.keys.reserve(d->held.size());
            for (const Private::Entry &entry : std::as_const(d->held))
                k.keys.append(entry.keys);
            k.order = d->order;
            d->kept.prepend(std::move(k));
            while (d->kept.size() > Private::kKept) {
                d->putAside(d->kept.last());
                d->kept.removeLast();
            }
        }
    }
    if (!tracks.isEmpty()) {
        d->shownData = tracks.constData();
        d->shownSize = tracks.size();
        d->shownUnchanged = true;
    }
    letGoUnheld(); // T-REUSE round 2: only lists somebody else holds stay
    endResetModel();
    emit summaryChanged();
    // After the call's own work: each track's search value is made later, in pieces.
    if (allMade)
        return;
    d->todo.reserve(d->held.size());
    for (int slot = 0; slot < d->held.size(); ++slot) {
        if (d->held.at(slot).live)
            d->todo.append(slot);
    }
    if (!d->todo.isEmpty())
        d->timer->start();
}

void TrackListModel::upsertTracks(const QList<LibraryTrack> &tracks)
{
    if (tracks.isEmpty())
        return;
    d->shownUnchanged = false; // no longer the list given: nothing made for it is kept

    // T-ROWS: more than 50 at once is one change of layout, not a reset. Still
    // only the tracks named are prepared; they are sorted among themselves
    // and merged into the order kept, and every persistent index follows its
    // track to the row it has afterwards.
    if (tracks.size() > 50) {
        emit layoutAboutToBeChanged();
        const QModelIndexList from = persistentIndexList();
        QList<Private::Pinned> pinned;
        pinned.reserve(from.size());
        for (const QModelIndex &index : from)
            pinned.append(d->pin(index.row(), index.column()));

        QList<int> touched;
        touched.reserve(tracks.size());
        QList<char> seen;
        for (const LibraryTrack &track : tracks) {
            const int slot = d->put(track, true);
            if (seen.size() <= slot)
                seen.resize(d->held.size(), 0);
            if (!seen.at(slot)) {
                seen[slot] = 1;
                touched.append(slot);
            }
        }
        for (const int slot : std::as_const(touched)) {
            Private::Entry &entry = d->held[slot];
            entry.shown = d->accepts(entry.track, &entry.cache);
        }
        d->mergeIn(touched);
        d->rebuildShown();
        for (const int slot : std::as_const(touched))
            d->enqueue(slot);

        QModelIndexList to;
        to.reserve(from.size());
        for (const Private::Pinned &pin : std::as_const(pinned)) {
            const int row = d->rowOfId(pin.id);
            to.append(row >= 0 ? index(row, pin.column) : QModelIndex());
        }
        changePersistentIndexList(from, to);
        emit layoutChanged();
        emit summaryChanged();
        return;
    }

    const int lastColumn = int(d->columns.size()) - 1;
    for (const LibraryTrack &track : tracks) {
        const auto queue = qScopeGuard([&]() {
            const auto at = d->slotOf.constFind(track.id);
            if (at != d->slotOf.constEnd())
                d->enqueue(at.value());
        });
        // Everything is worked out before the first signal, from the keys the
        // rows have now and the keys of this track as it is now.
        const QList<PreparedValue> keys = d->prepareKeys(track);
        SearchCache cache;
        const bool accepted = d->accepts(track, &cache);
        const auto found = d->slotOf.constFind(track.id);

        if (found == d->slotOf.constEnd()) {
            const qint64 seq = d->nextSeq;
            const Private::Place place { &keys, &track.path, seq };
            const int orderAt = d->lowerBound(d->order, place, -1);
            const int row = accepted ? d->lowerBound(d->shown, place, -1) : -1;
            const int slot = d->allocate();
            Private::Entry &entry = d->held[slot];
            entry.track = track;
            entry.cache = std::move(cache);
            entry.keys = keys;
            entry.seq = seq;
            entry.live = true;
            ++d->nextSeq;
            d->slotOf.insert(track.id, slot);
            d->order.insert(orderAt, slot);
            if (row >= 0) {
                beginInsertRows({ }, row, row);
                d->shown.insert(row, slot);
                entry.shown = true;
                d->shownBytes += track.sizeBytes;
                d->shownMs += static_cast<qint64>(track.tags.audio.durationMs);
                endInsertRows();
            }
            continue;
        }

        const int slot = found.value();
        const int oldRow = d->rowFor(slot);
        const int oldOrder = d->orderIndexOf(slot);
        const Private::Place place { &keys, &track.path, d->held.at(slot).seq };
        const int newOrder = d->lowerBound(d->order, place, oldOrder);
        const int newRow = accepted ? d->lowerBound(d->shown, place, oldRow) : -1;

        // The track takes the place of the old one in the data; the rows are
        // moved, inserted or removed around it.
        const auto replace = [&]() {
            Private::Entry &entry = d->held[slot];
            if (entry.shown) {
                d->shownBytes -= entry.track.sizeBytes;
                d->shownMs -= static_cast<qint64>(entry.track.tags.audio.durationMs);
            }
            entry.track = track;
            entry.cache = std::move(cache);
            entry.keys = keys;
            entry.shown = accepted;
            if (accepted) {
                d->shownBytes += track.sizeBytes;
                d->shownMs += static_cast<qint64>(track.tags.audio.durationMs);
            }
            if (newOrder != oldOrder)
                d->order.move(oldOrder, newOrder);
        };

        if (oldRow >= 0 && accepted) {
            if (newRow == oldRow) {
                replace();
            } else {
                // Moving down, the destination is the row after the new one.
                beginMoveRows({ }, oldRow, oldRow, { }, newRow > oldRow ? newRow + 1 : newRow);
                replace();
                d->shown.move(oldRow, newRow);
                endMoveRows();
            }
            const int row = newRow;
            emit dataChanged(index(row, 0), index(row, lastColumn));
        } else if (oldRow >= 0) {
            beginRemoveRows({ }, oldRow, oldRow);
            replace();
            d->shown.removeAt(oldRow);
            endRemoveRows();
        } else if (accepted) {
            beginInsertRows({ }, newRow, newRow);
            replace();
            d->shown.insert(newRow, slot);
            endInsertRows();
        } else {
            replace();
        }
    }
    emit summaryChanged();
}

void TrackListModel::removeTracks(const QList<qint64> &ids)
{
    bool anyPresent = false;
    for (const qint64 id : ids) {
        if (d->slotOf.contains(id)) {
            anyPresent = true;
            break;
        }
    }
    if (!anyPresent)
        return;
    d->shownUnchanged = false; // no longer the list given: nothing made for it is kept

    // T-ROWS: more than 50 at once is one change of layout, not a reset.
    // Nothing is prepared; an index of a track that went is made invalid.
    if (ids.size() > 50) {
        emit layoutAboutToBeChanged();
        const QModelIndexList from = persistentIndexList();
        QList<Private::Pinned> pinned;
        pinned.reserve(from.size());
        for (const QModelIndex &index : from)
            pinned.append(d->pin(index.row(), index.column()));

        for (const qint64 id : ids) {
            const auto found = d->slotOf.constFind(id);
            if (found != d->slotOf.constEnd())
                d->release(found.value());
        }
        d->order.removeIf([this](int slot) { return !d->held.at(slot).live; });
        d->rebuildShown();

        QModelIndexList to;
        to.reserve(from.size());
        for (const Private::Pinned &pin : std::as_const(pinned)) {
            const int row = d->rowOfId(pin.id);
            to.append(row >= 0 ? index(row, pin.column) : QModelIndex());
        }
        changePersistentIndexList(from, to);
        emit layoutChanged();
        emit summaryChanged();
        return;
    }

    for (const qint64 id : ids) {
        const auto found = d->slotOf.constFind(id);
        if (found == d->slotOf.constEnd())
            continue;
        const int slot = found.value();
        const int row = d->rowFor(slot);
        const int orderAt = d->orderIndexOf(slot);
        if (row >= 0)
            beginRemoveRows({ }, row, row);
        if (row >= 0) {
            d->shownBytes -= d->trackAt(slot).sizeBytes;
            d->shownMs -= static_cast<qint64>(d->trackAt(slot).tags.audio.durationMs);
            d->shown.removeAt(row);
        }
        d->order.removeAt(orderAt);
        d->release(slot);
        if (row >= 0)
            endRemoveRows();
    }
    emit summaryChanged();
}

void TrackListModel::setFilter(const SearchQuery &query)
{
    d->lastKey.restart(); // T-REUSE round 3: nothing is freed for the next kQuietMs
    if (!d->waiting.isEmpty()) {
        if (!d->holdSince.isValid())
            d->holdSince.start();
        d->freeTimer->start(d->mustFree() ? 0 : Private::kQuietMs);
    }
    if (query == d->filter)
        return;
    beginResetModel();
    d->filter = query;
    d->refilter(); // the kept order stays: a keystroke sorts nothing
    endResetModel();
    emit summaryChanged();
    // G3-LOCK: the quiet window runs from the end of the key's work as well as from its start.
    // Only the bound (mustFree) frees sooner.
    d->lastKey.restart();
    if (!d->waiting.isEmpty() && !d->mustFree())
        d->freeTimer->start(Private::kQuietMs);
}

bool TrackListModel::searchIgnoresAccents() const
{
    return d->options.ignoreAccents;
}

void TrackListModel::setSearchIgnoresAccents(bool on)
{
    // T-MODEL "Accents": nothing is folded and no row changes in this call. Every track is
    // queued to be folded again in the pieces of "Prepared ahead"; the last piece works the
    // rows out for the filter in force.
    if (on == d->options.ignoreAccents)
        return;
    d->options.ignoreAccents = on;
    d->todo.clear();
    d->todoAt = 0;
    d->todo.reserve(d->held.size());
    for (int slot = 0; slot < d->held.size(); ++slot) {
        if (d->held.at(slot).live)
            d->todo.append(slot);
    }
    d->refilterPending = !d->todo.isEmpty();
    if (d->refilterPending)
        d->timer->start();
    else
        d->timer->stop();
}

int TrackListModel::totalCount() const
{
    return int(d->slotOf.size());
}

qint64 TrackListModel::trackId(int row) const
{
    if (row < 0 || row >= d->shown.size())
        return 0;
    return d->trackAt(d->shown.at(row)).id;
}

int TrackListModel::rowOf(qint64 id) const
{
    const auto found = d->slotOf.constFind(id);
    return found == d->slotOf.constEnd() ? -1 : d->rowFor(found.value());
}

QString TrackListModel::summary() const
{
    return formatTrackSummary(int(d->shown.size()), d->shownBytes, d->shownMs);
}

void TrackListModel::save(QSettings &settings, const QString &group) const
{
    settings.setValue(group + QStringLiteral("/columns"), d->columns);
    settings.setValue(group + QStringLiteral("/sort"), d->sortFields);
}

void TrackListModel::load(QSettings &settings, const QString &group)
{
    const QStringList storedColumns
        = settings.value(group + QStringLiteral("/columns")).toStringList();
    if (!setColumns(storedColumns))
        setColumns(defaultColumns());
    const QStringList storedSort = settings.value(group + QStringLiteral("/sort")).toStringList();
    setSortFields(storedSort.isEmpty() ? defaultSort() : storedSort);
}

int TrackListModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(d->shown.size());
}

int TrackListModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(d->columns.size());
}

QVariant TrackListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= d->shown.size() || index.column() >= d->columns.size())
        return { };
    const LibraryTrack &track = d->trackAt(d->shown.at(index.row()));
    const QString &field = d->columns.at(index.column());
    switch (role) {
    case Qt::DisplayRole: {
        const LibraryFieldSource source(track);
        const QString value = source.value(field).value_or(QString());
        // T-MODEL: a Love column shows a sign for its value; sorting and search keep the letter.
        if (field.compare(QLatin1String("Love"), Qt::CaseInsensitive) == 0) {
            if (value == QLatin1String("L"))
                return QStringLiteral(u"\u2665");
            if (value == QLatin1String("B"))
                return QStringLiteral(u"\u2298");
        }
        return value;
    }
    case Qt::ToolTipRole:
        return track.path;
    case Qt::TextAlignmentRole:
        return alignmentFor(field);
    case TrackIdRole:
        return track.id;
    case MissingRole:
        return track.missing;
    default:
        return { };
    }
}

QVariant TrackListModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || section < 0 || section >= d->columns.size())
        return { };
    const QString &field = d->columns.at(section);
    switch (role) {
    case Qt::DisplayRole:
        return field;
    case Qt::TextAlignmentRole:
        return alignmentFor(field);
    default:
        return { };
    }
}

}
