#include "playqueue.h"

#include <utility>

// Q-NEXT: Next and Previous in list order, or along the shuffle round, and repeat.
// Q-SHUFFLE: the round (m_upcoming) and the way back (m_history), both held as
// entry ids so that they stay with their entries. Spec: docs/spec/play-queue.md.
namespace linuxbee {

namespace {

// Where the entry with this id sits in the list, or -1 when it is not there.
int indexOfId(const QList<PlayQueue::Entry> &entries, qint64 id)
{
    for (int i = 0; i < entries.size(); ++i) {
        if (entries.at(i).entryId == id)
            return i;
    }
    return -1;
}

// Every entry's place by its id, for a call that may look through a whole round.
QHash<qint64, int> placesById(const QList<PlayQueue::Entry> &entries)
{
    QHash<qint64, int> places;
    places.reserve(entries.size());
    for (int i = 0; i < entries.size(); ++i)
        places.insert(entries.at(i).entryId, i);
    return places;
}

}

struct PlayQueue::Ahead {
    int target = -1; // the new current index, or -1: nowhere to go
    qsizetype taken = -1; // shuffle: the place in the round it is taken from
    std::optional<QList<qint64>> round; // shuffle: a new round had to be dealt, this one
    std::optional<std::mt19937> drawn; // and the random sequence after dealing it
};

void PlayQueue::setPassOver(std::function<bool(const QString &path)> cannotPlay)
{
    m_passOver = std::move(cannotPlay);
    emit nextChanged();
}

void PlayQueue::passOverChanged()
{
    emit nextChanged();
}

bool PlayQueue::canPlay(int index) const
{
    return !m_passOver || !m_passOver(m_entries.at(index).path);
}

// Where Next goes, from the current entry or, with none, from the place the queue remembers. It
// changes nothing: a new round under Repeat::All is dealt on a copy of the random sequence, and
// next() keeps both only when it takes an entry from that round.
PlayQueue::Ahead PlayQueue::lookAhead(bool automatic) const
{
    Ahead ahead;
    const int n = count();
    if (n == 0)
        return ahead;
    if (m_current >= 0 && automatic && m_repeat == Repeat::One) {
        if (canPlay(m_current))
            ahead.target = m_current;
        return ahead;
    }

    if (!m_shuffle) {
        int index = m_current < 0 ? m_resumeAt : m_current + 1;
        // Once round at most; under Repeat::All the last one looked at is the current entry.
        for (int looked = 0; looked < n; ++looked, ++index) {
            if (index >= n) {
                if (m_repeat != Repeat::All)
                    break;
                index -= n;
            }
            if (canPlay(index)) {
                ahead.target = index;
                break;
            }
        }
        return ahead;
    }

    QHash<qint64, int> places;
    QSet<qint64> refused; // so that no entry of a round is asked about twice
    const auto take = [&](const QList<qint64> &ids) {
        for (qsizetype i = 0; i < ids.size(); ++i) {
            const qint64 id = ids.at(i);
            if (refused.contains(id))
                continue;
            // With nothing passed over the first one is taken: no table for that.
            if (m_passOver && places.isEmpty())
                places = placesById(m_entries);
            const int index = m_passOver ? places.value(id, -1) : indexOfId(m_entries, id);
            if (index < 0)
                continue;
            if (!canPlay(index)) {
                refused.insert(id);
                continue;
            }
            ahead.target = index;
            ahead.taken = i;
            return true;
        }
        return false;
    };
    if (take(m_upcoming) || m_repeat != Repeat::All)
        return ahead;
    std::mt19937 copy = m_random;
    const QList<qint64> round = dealRound(copy);
    if (take(round)) {
        ahead.round = round;
        ahead.drawn = copy;
    } else if (m_current >= 0 && canPlay(m_current)) {
        ahead.target = m_current; // every other entry is passed over: it follows itself
    }
    return ahead;
}

int PlayQueue::next(bool automatic)
{
    const Ahead ahead = lookAhead(automatic);
    if (ahead.target < 0)
        return -1;
    if (ahead.taken >= 0) { // shuffle: it leaves the round, what was passed over stays
        if (ahead.round) {
            m_upcoming = *ahead.round;
            m_random = *ahead.drawn;
        }
        m_upcoming.removeAt(ahead.taken);
        if (m_current >= 0)
            m_history.append(m_entries.at(m_current).entryId);
    }
    setCurrentInternal(ahead.target);
    return ahead.target;
}

// Q-PEEK: the same look as next(), without the moving.
std::optional<PlayQueue::Entry> PlayQueue::peekNext(bool automatic) const
{
    const Ahead ahead = lookAhead(automatic);
    if (ahead.target < 0)
        return std::nullopt;
    return m_entries.at(ahead.target);
}

// Previous. Under shuffle it goes back through the way back and never wraps.
int PlayQueue::previous()
{
    const int n = count();
    if (n == 0)
        return -1;

    if (m_shuffle) {
        QHash<qint64, int> places;
        QSet<qint64> refused;
        int target = -1;
        qsizetype at = m_history.size() - 1;
        for (; at >= 0; --at) {
            const qint64 id = m_history.at(at);
            if (refused.contains(id))
                continue;
            if (m_passOver && places.isEmpty())
                places = placesById(m_entries);
            const int index = m_passOver ? places.value(id, -1) : indexOfId(m_entries, id);
            if (index >= 0 && canPlay(index)) {
                target = index;
                break;
            }
            refused.insert(id);
        }
        if (target < 0)
            return -1;
        // What was gone past goes back into the round, in its order, and then the current one.
        QList<qint64> back = m_history.mid(at + 1);
        const bool passed = !back.isEmpty();
        if (m_current >= 0)
            back.append(m_entries.at(m_current).entryId);
        m_history.resize(at);
        m_upcoming = back + m_upcoming;
        const bool stays = target == m_current;
        setCurrentInternal(target);
        if (stays && passed)
            emit nextChanged(); // the round changed, and no other signal tells of it
        return target;
    }

    int index = m_current < 0 ? m_resumeAt - 1 : m_current - 1;
    for (int looked = 0; looked < n; ++looked, --index) {
        if (index < 0) {
            if (m_repeat != Repeat::All)
                break;
            index += n;
        }
        if (canPlay(index)) {
            setCurrentInternal(index);
            return index;
        }
    }
    return -1;
}

bool PlayQueue::hasNext(bool automatic) const
{
    if (m_passOver)
        return lookAhead(automatic).target >= 0;
    // With nothing passed over the answer needs no look, and no round dealt on a copy.
    const int n = count();
    if (n == 0)
        return false;
    if (m_current >= 0 && automatic && m_repeat == Repeat::One)
        return true;
    if (m_shuffle)
        return !m_upcoming.isEmpty() || m_repeat == Repeat::All;
    const int from = m_current < 0 ? m_resumeAt : m_current + 1;
    return from < n || m_repeat == Repeat::All;
}

PlayQueue::Repeat PlayQueue::repeat() const
{
    return m_repeat;
}

void PlayQueue::setRepeat(Repeat repeat)
{
    if (repeat == m_repeat)
        return;
    m_repeat = repeat;
    emit modeChanged();
    emit nextChanged();
}

// Switching shuffle on starts a round and an empty way back. Switching it on
// again starts a new round with the new seed and keeps the way back. Switching
// it off drops both and leaves Next in list order.
void PlayQueue::setShuffle(bool on, quint32 seed)
{
    if (on) {
        if (!m_shuffle) {
            m_shuffle = true;
            m_history.clear();
            emit modeChanged();
        }
        m_random.seed(seed);
        reshuffle();
        emit nextChanged(); // a new round was dealt, and no other signal tells of it
        return;
    }
    if (!m_shuffle)
        return;
    m_shuffle = false;
    m_upcoming.clear();
    m_history.clear();
    emit modeChanged();
    emit nextChanged();
}

// A new round: every entry except the current one, in the order the seed's
// random sequence gives (Fisher-Yates; m_random % n is the same on every platform).
void PlayQueue::reshuffle()
{
    m_upcoming = dealRound(m_random);
}

// The dealing itself, on the random sequence it is given: reshuffle() hands it the queue's own,
// peekNext() a copy, so that looking leaves the sequence as it was.
QList<qint64> PlayQueue::dealRound(std::mt19937 &random) const
{
    const qint64 current = m_current >= 0 ? m_entries.at(m_current).entryId : qint64(-1);
    QList<qint64> round;
    for (const Entry &entry : std::as_const(m_entries)) {
        if (entry.entryId != current)
            round.append(entry.entryId);
    }
    for (int i = round.size() - 1; i > 0; --i) {
        const int j = int(random() % quint32(i + 1));
        std::swap(round[i], round[j]);
    }
    return round;
}

}
