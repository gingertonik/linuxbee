#pragma once

#include "search/search.h"
#include "sort/fieldsort.h"
#include "tracklist/tracklistmodel.h"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>

class QTimer;

namespace linuxbee::ui {

// The state behind TrackListModel, shared by tracklistmodel.cpp (changes and
// the Qt model overrides) and tracklistorder.cpp (sorting and filtering).
struct TrackListModel::Private {
    struct SortKey {
        QString field;
        bool descending = false;
    };

    // One track, with what is kept beside it.
    struct Entry {
        LibraryTrack track;
        SearchCache cache; // S-CACHE: emptied when the track is replaced
        QList<PreparedValue>
            keys; // T-ROWS: the sort keys in force, prepared; none in the given order
        qint64 seq = 0; // the place in the order given: a replaced track keeps it
        bool live = false; // false for a slot that is free
        bool shown = false; // has a row
    };

    // What a comparison of two tracks reads. The pointers outlive the call.
    struct Place {
        const QList<PreparedValue> *keys;
        const QString *path;
        qint64 seq;
    };

    // T-REUSE: what one list given to setTracks was made into, kept so that the very same list,
    // given again under the same sort, is neither prepared nor sorted again.
    struct Kept {
        QList<LibraryTrack> list; // held, so its data cannot change; compared by data pointer
        QStringList sortFields;
        bool givenOrder = false;
        QList<QList<PreparedValue>> keys; // by slot
        QList<int> order; // slots
        QList<SearchCache> searches; // by slot: what "Prepared ahead" made while it was on show
        // T-REUSE round 3: whether every live track's search value was made, for the fields and
        // the way of folding named here, when the values were kept. Such a list that comes back
        // is not queued for "Prepared ahead" again.
        bool allMade = false;
        QStringList madeFields;
        bool madeHeedingAccents = false;
    };
    static constexpr int kKept = 16;
    QList<Kept> kept; // most recently used first
    // T-REUSE "Search values", round 2: the kept entries of lists let go (the tracks, their keys,
    // the order and the search values), moved here (not copied) and freed one entry for each pass
    // of `freeTimer` (the model's child), on the UI thread, never inside the call that let them go.
    QList<Kept> waiting;
    QTimer *freeTimer = nullptr;
    // T-REUSE round 3: nothing is freed within kQuietMs of a key (`setFilter`), so a turn that
    // frees an entry never carries a key.
    static constexpr int kQuietMs = 250;
    QElapsedTimer lastKey; // restarted by every `setFilter`; not valid before the first key
    // Milliseconds of the quiet window left, 0 when it is over (or there was no key).
    int quietLeft() const
    {
        if (!lastKey.isValid())
            return 0;
        const qint64 spent = lastKey.elapsed();
        return spent >= kQuietMs ? 0 : int(kQuietMs - spent);
    }
    // T-REUSE round 4: the hold is bounded. More than kMaxWaiting entries waiting, or freeing put
    // off for kHoldMaxMs, frees one entry on the next turn, inside the quiet window too.
    static constexpr int kMaxWaiting = 4;
    static constexpr int kHoldMaxMs = 2000;
    QElapsedTimer holdSince; // started at the first put-off, invalidated by any free
    bool mustFree() const
    {
        return waiting.size() > kMaxWaiting
            || (holdSince.isValid() && holdSince.elapsed() >= kHoldMaxMs);
    }
    // Moves a kept entry being let go to `waiting`, and starts `freeTimer`.
    void putAside(Kept &k);
    // FREE-SLICES: a turn frees at most kSlice tracks of the first waiting entry (with their keys
    // and search values). Answers true when nothing of the entry is left.
    static constexpr qsizetype kSlice = 2000;
    bool freeSlice(Kept &k);
    mutable qint64 keysPrepared = 0;
    // T-REUSE "Search values": the list on show (its data and size; not held here, so that
    // letGoUnheld still sees who holds it) and whether it is still the list as given.
    const void *shownData = nullptr;
    qsizetype shownSize = 0;
    bool shownUnchanged = false;

    // Tracks live in `held` at numbers (slots) that do not change while the
    // track is held, so a removal moves no other track's slot and rebuilds
    // no index.
    QList<Entry> held;
    QList<int> freeSlots;
    QHash<qint64, int> slotOf; // track id -> slot
    qint64 nextSeq = 0;
    QStringList columns;
    QStringList sortFields;
    QList<SortKey> sortKeys; // sortFields, taken apart
    bool givenOrder = false; // T-GIVEN: show the tracks as given, the keys decide nothing
    SearchQuery filter;
    // T-MODEL "Accents": the options every match and every preparation uses (the default
    // fields, made once) and, after a change of the way, whether the rows still have to be
    // worked out again when the last piece is done.
    SearchOptions options;
    bool refilterPending = false;
    QList<int> order; // slots: every track, in the order the keys (or the order given) give
    QList<int> shown; // slots, in the order shown: the rows
    qint64 shownBytes = 0;
    qint64 shownMs = 0;

    // T-MODEL "Prepared ahead": slots whose search value may not be made yet, worked
    // through from todoAt, at most kPiece of them for each pass of `timer` (the model's child).
    static constexpr int kPiece = 256;
    QTimer *timer = nullptr;
    QList<int> todo;
    qsizetype todoAt = 0;
    // Queues a slot, and starts the timer.
    void enqueue(int slot);
    // One piece: prepares at most kPiece queued tracks; stops the timer when none is left.
    // True when that was the last piece of a change of the way of folding and the rows are
    // to be worked out again now (a filter is in force).
    bool prepareSome();
    // True when the track's search value is made, the way the options ask for.
    bool madeFor(const SearchCache &cache, const QStringList &fields) const
    {
        return cache.joinedMade && cache.joinedFor == fields
            && cache.accentsHeeded == !options.ignoreAccents;
    }
    // True when every live track's search value is made.
    bool allPrepared() const;

    const LibraryTrack &trackAt(int slot) const { return held.at(slot).track; }

    void setSortFields(const QStringList &fields)
    {
        sortFields = fields;
        sortKeys.clear();
        for (const QString &name : std::as_const(fields)) {
            const bool descending = name.startsWith(QLatin1Char('-'));
            sortKeys.append(SortKey { descending ? name.mid(1) : name, descending });
        }
    }

    int allocate()
    {
        if (!freeSlots.isEmpty())
            return freeSlots.takeLast();
        held.append(Entry());
        return int(held.size()) - 1;
    }

    void release(int slot)
    {
        slotOf.remove(held.at(slot).track.id);
        held[slot] = Entry();
        freeSlots.append(slot);
    }

    // The sort keys of one track, prepared. None in the given order.
    QList<PreparedValue> prepareKeys(const LibraryTrack &track) const;

    // Adds the track, or replaces the one with its id (keeping its place in
    // the order given). Touches neither `order` nor `shown`. Returns the slot.
    int put(const LibraryTrack &track, bool prepare)
    {
        const auto found = slotOf.constFind(track.id);
        int slot = 0;
        if (found != slotOf.constEnd()) {
            slot = found.value();
        } else {
            slot = allocate();
            slotOf.insert(track.id, slot);
            held[slot].seq = nextSeq++;
            held[slot].live = true;
        }
        Entry &entry = held[slot];
        entry.track = track;
        entry.cache = SearchCache(); // the track changed: what was folded goes
        entry.keys = prepare ? prepareKeys(track) : QList<PreparedValue>();
        return slot;
    }

    Place placeOf(int slot) const
    {
        const Entry &entry = held.at(slot);
        return Place { &entry.keys, &entry.track.path, entry.seq };
    }

    // True when `a` comes before `b`: the keys, then the path, then the order given.
    bool before(const Place &a, const Place &b) const;

    // Where `place` goes in `list` (`order` or `shown`, both in order), by
    // binary search over the kept keys. With `skip` >= 0 the entry at that
    // index is left out, and the answer is an index in the list without it.
    int lowerBound(const QList<int> &list, const Place &place, int skip) const;

    // The index of a slot in `order`, and its row (-1 when not shown).
    int orderIndexOf(int slot) const { return lowerBound(order, placeOf(slot), -1); }
    int rowFor(int slot) const
    {
        return held.at(slot).shown ? lowerBound(shown, placeOf(slot), -1) : -1;
    }

    // Whether the filter accepts the track as it is; folds into `cache`.
    bool accepts(const LibraryTrack &track, SearchCache *cache) const;

    // Prepares the keys of every track (nothing in the given order). Defined
    // in tracklistorder.cpp.
    void prepareAll();
    // Puts every track in order by the keys kept: prepares nothing, compares
    // prepared values only. Defined in tracklistorder.cpp.
    void sortKept();
    // Filters order into shown, the rows' flags, shownBytes and shownMs. Sorts
    // nothing and prepares no value; folds only what the caches do not have.
    // Defined in tracklistorder.cpp.
    void refilter();
    // T-ROWS, more than 50: takes the slots given (each once) out of `order` and
    // puts them back where their keys say, by sorting them among themselves
    // and merging them into the order kept. The rest is not sorted again.
    void mergeIn(QList<int> moved);
    // T-ROWS, more than 50: builds `shown`, shownBytes and shownMs again from
    // the rows' flags, in `order`. Filters nothing and prepares nothing.
    void rebuildShown();
    // T-ROWS, more than 50: a persistent index, taken apart before the change
    // and put back after it.
    struct Pinned {
        qint64 id = 0; // -1 for an index that pointed at no row
        int column = 0;
    };
    Pinned pin(int row, int column) const
    {
        return Pinned { row >= 0 && row < shown.size() ? trackAt(shown.at(row)).id : -1, column };
    }
    // The row the track has now, -1 when it is gone or not shown.
    int rowOfId(qint64 id) const
    {
        const auto found = slotOf.constFind(id);
        return found == slotOf.constEnd() ? -1 : rowFor(found.value());
    }
    // All three, for a change of the keys or of every track.
    void reorder()
    {
        prepareAll();
        sortKept();
        refilter();
    }
};

}
