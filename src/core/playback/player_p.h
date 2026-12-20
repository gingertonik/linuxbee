#pragma once
#include "playback/player.h"

#include <optional>
#include <utility>

#include "remote/remote.h"

// The state the player keeps, shared by player.cpp (the state machine) and
// playeraccounting.cpp (X-LISTEN and X-COUNT). Not part of the public API.
namespace linuxbee {

// It is a QObject child of the player, so the player owns it and deletes it
// (the header declares no destructor).
struct Player::Private : public QObject {
    // X-NEXT: Previous goes back to the start of a track that is more than
    // this far in (in ms), and to the track before otherwise.
    static constexpr qint64 kRestartPastMs = 3000;

    Private(Player *owner, PlayQueue *queueIn, AudioBackend *backendIn)
        : QObject(owner)
        , q(owner)
        , queue(queueIn)
        , backend(backendIn)
    {
    }

    Player *q;
    PlayQueue *queue;
    AudioBackend *backend;
    State state = State::Stopped;
    QString path; // the track last started
    qint64 entryId = 0; // the queue entry last started; 0 for none yet
    qint64 position = 0; // the last report or seek (the listening starts here)
    qint64 duration = 0; // 0 until the backend says
    double volume = 1.0;
    bool muted = false;
    bool stopAfterCurrentOn = false;
    bool ownQueueMove = false; // true only while the player itself moves the queue
    std::function<double(const QString &path)> trackVolume; // X-VOLUME; empty: 1
    PlayCountRule countRule; // Q-COUNT, set by setCountRule
    qint64 heardMs = 0; // X-LISTEN: time heard of the current play
    bool accounted = false; // X-COUNT: the current play has been counted or refused
    int failedInRow = 0; // X-ERROR: tracks in a row that could not be played
    // X-JOIN: what the backend has been told is next. namedEntryId is 0 when none is named (after a
    // load, a stop or a clearNext); lastToken stays after a clearNext, so a join that crossed it
    // is still known.
    qint64 namedEntryId = 0;
    QString namedPath;
    quint64 lastToken = 0; // the token of the last setNext; fresh ones count up from 1

    void setState(State next)
    {
        if (next == state)
            return;
        state = next;
        emit q->stateChanged(state);
    }

    // X-SEEK: a position is kept, and passed on when it changes.
    void setPosition(qint64 ms)
    {
        if (ms == position)
            return;
        position = ms;
        emit q->positionChanged(ms);
    }

    // X-SEEK: a duration is kept, and passed on when it changes.
    void setDuration(qint64 ms)
    {
        if (ms == duration)
            return;
        duration = ms;
        emit q->durationChanged(ms);
    }

    void onBackendDuration(qint64 ms)
    {
        if (state != State::Stopped)
            setDuration(ms);
    }

    // X-VOLUME: the factor of a path (a factor below 0 counts as 0); 1 with no function.
    double factorOf(const QString &of) const
    {
        return trackVolume ? qMax(0.0, trackVolume(of)) : 1.0;
    }

    // X-VOLUME, split (G-2): the backend gets the user's volume (0 when muted) and, apart, the
    // playing track's factor; it multiplies them. With no track there is no factor to ask about,
    // so it is 1. Only the playing track is asked: the next track's factor goes with setNext, and
    // by setNextGain when the factor function changes (setTrackVolume).
    void applyVolume()
    {
        const double factor = path.isEmpty() ? 1.0 : factorOf(path);
        backend->setVolume(muted ? 0.0 : volume);
        backend->setGain(factor);
    }

    // The entry the queue is on now, 0 for none.
    qint64 queueCurrentId() const
    {
        const int index = queue->currentIndex();
        return index < 0 ? 0 : queue->entries().at(index).entryId;
    }

    // X-JOIN: name what the queue would play next by itself, or take the naming back. It acts
    // when the queue is on the track playing or has no current entry (cleared, or the playing
    // entry removed: peekNext answers from the remembered place), and not while the player
    // itself moves the queue (nextChanged comes before the new track has started) or while the
    // current entry is another one. It tells the backend only when the answer is another entry
    // than the one named, unless `force`.
    void nameNext(bool force)
    {
        const qint64 current = queueCurrentId();
        if (ownQueueMove || entryId == 0 || (current != 0 && current != entryId))
            return;
        std::optional<PlayQueue::Entry> peek;
        if (!stopAfterCurrentOn)
            peek = queue->peekNext(true);
        // RM-READ: a remote entry is never named to a backend that does not play remote; it
        // counts as no next file. One that does (RM-PLAY) is named it as any other.
        if (peek && remote::claimsRemote(peek->path) && !backend->playsRemote())
            peek.reset();
        if (!peek) {
            if (namedEntryId != 0) {
                backend->clearNext();
                namedEntryId = 0;
                namedPath.clear();
            }
            return;
        }
        if (!force && peek->entryId == namedEntryId)
            return;
        namedEntryId = peek->entryId;
        namedPath = peek->path;
        backend->setNext(peek->path, factorOf(peek->path), ++lastToken);
    }

    // The queue's nextChanged, and a change of stop after current: only with a track playing.
    void updateNext()
    {
        if (state != State::Stopped)
            nameNext(false);
    }

    // X-STATE: load the file, set the volume, play. Position and duration
    // start at 0. trackChanged only for a different queue entry. The
    // previous play is counted first (X-COUNT), if it has not been yet.
    void startEntry(const PlayQueue::Entry &entry)
    {
        accountCurrent(true);
        heardMs = 0;
        accounted = false;
        const bool newTrack = entry.entryId != entryId;
        entryId = entry.entryId;
        path = entry.path;
        setPosition(0);
        setDuration(0);
        if (remote::claimsRemote(path) && !backend->playsRemote()) {
            // RM-READ: the backend is given no remote path. The entry starts as any other and
            // fails from the event loop (X-BACKEND, X-ERROR), for this entry only.
            backend->stop();
            namedEntryId = 0;
            namedPath.clear();
            setState(State::Playing);
            if (newTrack)
                emit q->trackChanged(path);
            const qint64 failing = entryId;
            QMetaObject::invokeMethod(
                this,
                [this, failing] {
                    if (entryId == failing)
                        onFailed(QStringLiteral("Navidrome songs cannot be played yet."));
                },
                Qt::QueuedConnection);
            return;
        }
        backend->load(path);
        namedEntryId = 0; // X-JOIN: a load forgets the next file named
        namedPath.clear();
        applyVolume();
        nameNext(true); // X-JOIN, X-VOLUME: after the load, before it sounds
        backend->play();
        setState(State::Playing);
        if (newTrack)
            emit q->trackChanged(path);
    }

    // The player's own queue moves. The queue announces them through
    // currentChanged, and that announcement must not start the track again.
    int nextFromQueue(bool automatic)
    {
        ownQueueMove = true;
        const int index = queue->next(automatic);
        ownQueueMove = false;
        return index;
    }

    int previousFromQueue()
    {
        ownQueueMove = true;
        const int index = queue->previous();
        ownQueueMove = false;
        return index;
    }

    // X-QUEUE: a different current entry, made by anyone but the player, is
    // started whatever the state. Nothing current (a removed entry) changes
    // nothing here. A user step, so it starts the failure count afresh.
    void onQueueCurrentChanged(int index)
    {
        if (ownQueueMove || index < 0)
            return;
        const QList<PlayQueue::Entry> entries = queue->entries();
        const PlayQueue::Entry &entry = entries.at(index);
        if (entry.entryId != entryId) {
            failedInRow = 0;
            startEntry(entry);
        }
    }

    // X-SEEK: the target is held between 0 and the duration (no upper limit
    // while the duration is unknown). Only while Playing or Paused.
    void seek(qint64 ms)
    {
        failedInRow = 0;
        if (state == State::Stopped)
            return;
        qint64 target = qMax<qint64>(0, ms);
        if (duration > 0)
            target = qMin(target, duration);
        backend->seek(target);
        setPosition(target);
    }

    // X-NEXT: back to the start of the track. Not a new play, so not counted.
    void restartTrack() { seek(0); }

    // X-NEXT: the user's Next, whatever the state. Nowhere to go: nothing.
    void next()
    {
        failedInRow = 0;
        const int index = nextFromQueue(false);
        if (index < 0)
            return;
        const QList<PlayQueue::Entry> entries = queue->entries();
        startEntry(entries.at(index));
    }

    // X-NEXT: restart a track more than three seconds in; otherwise the
    // track before, and with none, restart the track.
    void previous()
    {
        failedInRow = 0;
        if (state != State::Stopped && position > kRestartPastMs) {
            restartTrack();
            return;
        }
        const int index = previousFromQueue();
        if (index >= 0) {
            const QList<PlayQueue::Entry> entries = queue->entries();
            startEntry(entries.at(index));
            return;
        }
        if (state != State::Stopped)
            restartTrack();
    }

    // X-END steps 2 and 3. The queue moves on, as a track's end does. With
    // stop after current, the flag is cleared (and announced) and the player
    // stops without starting what the queue moved to. Otherwise that next
    // entry starts, and with none, the player stops.
    void advancePastEnd()
    {
        const int index = nextFromQueue(true);
        if (stopAfterCurrentOn) {
            stopAfterCurrentOn = false;
            emit q->stopAfterCurrentChanged(false);
            stop();
            return;
        }
        if (index < 0) {
            stop();
            return;
        }
        const QList<PlayQueue::Entry> entries = queue->entries();
        startEntry(entries.at(index));
    }

    // X-JOIN: the backend went on to the next file by itself. X-END's steps without a load.
    // A token that is not the last named is a crossed edit: as ended(), the queue's own next is
    // loaded. While stopped, ignored.
    void onAdvanced(quint64 token)
    {
        if (state == State::Stopped)
            return;
        if (token != lastToken) {
            onEnded();
            return;
        }
        failedInRow = 0;
        countStretchToEnd();
        accountCurrent(false);
        const int index = nextFromQueue(true);
        if (stopAfterCurrentOn) {
            stopAfterCurrentOn = false;
            emit q->stopAfterCurrentChanged(false);
            stop();
            return;
        }
        if (index < 0) {
            stop();
            return;
        }
        const PlayQueue::Entry entry = queue->entries().at(index);
        heardMs = 0;
        accounted = false;
        const bool newTrack = entry.entryId != entryId;
        entryId = entry.entryId;
        path = entry.path;
        namedEntryId = 0; // the file named is the one playing now
        namedPath.clear();
        setPosition(0);
        setDuration(0);
        applyVolume();
        nameNext(true);
        if (newTrack)
            emit q->trackChanged(path);
    }

    // X-END steps 1, 2 and 3. The file played to its end: it is counted, and
    // a file that plays to its end breaks any run of failures.
    void onEnded()
    {
        if (state == State::Stopped)
            return;
        failedInRow = 0;
        countStretchToEnd();
        accountCurrent(false);
        advancePastEnd();
    }

    // X-ERROR: the file cannot be played. It is reported and not counted,
    // however much was heard. The player then moves on as at a track's end.
    // Once as many tracks in a row have failed as the queue holds, it stops.
    void onFailed(const QString &message)
    {
        if (state == State::Stopped)
            return;
        accounted = true;
        emit q->playbackError(path, message);
        failedInRow++;
        if (failedInRow >= queue->count()) {
            stop();
            return;
        }
        advancePastEnd();
    }

    void play()
    {
        failedInRow = 0;
        if (state == State::Playing)
            return;
        if (state == State::Paused) {
            backend->play();
            setState(State::Playing);
            return;
        }
        // Stopped: the current entry, or with none, the one Next would go to.
        int index = queue->currentIndex();
        if (index < 0)
            index = nextFromQueue(false);
        if (index < 0)
            return;
        const QList<PlayQueue::Entry> entries = queue->entries();
        startEntry(entries.at(index));
    }

    void pause()
    {
        failedInRow = 0;
        if (state != State::Playing)
            return;
        backend->pause();
        setState(State::Paused);
    }

    void playPause()
    {
        if (state == State::Playing)
            pause();
        else
            play();
    }

    // X-STATE: the queue keeps its current entry and the track stays on show.
    // The play is counted (X-COUNT) as the user's doing.
    void stop()
    {
        failedInRow = 0;
        if (state == State::Stopped)
            return;
        accountCurrent(true);
        backend->stop();
        namedEntryId = 0; // X-JOIN: a stop forgets the next file named
        namedPath.clear();
        setPosition(0);
        setState(State::Stopped);
    }

    // X-VOLUME: the user's volume, held between 0 and 1. The backend is told
    // at once, with or without a track.
    void setVolume(double next)
    {
        const double clamped = qBound(0.0, next, 1.0);
        if (clamped == volume)
            return;
        volume = clamped;
        emit q->volumeChanged(volume);
        applyVolume();
    }

    void setMuted(bool on)
    {
        if (on == muted)
            return;
        muted = on;
        emit q->mutedChanged(muted);
        applyVolume();
    }

    void setTrackVolume(std::function<double(const QString &path)> factor)
    {
        trackVolume = std::move(factor);
        applyVolume();
        // X-VOLUME: the next track's factor by setNextGain; it is not named again (X-JOIN).
        if (namedEntryId != 0)
            backend->setNextGain(factorOf(namedPath));
    }

    // X-END step 2: the flag applies once, and is announced when it clears.
    void setStopAfterCurrent(bool on)
    {
        if (on == stopAfterCurrentOn)
            return;
        stopAfterCurrentOn = on;
        emit q->stopAfterCurrentChanged(on);
        updateNext(); // X-JOIN: on takes the next back, off names it again
    }

    // Defined in playeraccounting.cpp (X-LISTEN, X-COUNT).
    void onBackendPosition(qint64 ms);
    void countStretchToEnd();
    void accountCurrent(bool endedByUser);
};

}
