#include "remote/reach.h"

#include <QHash>
#include <QPointer>
#include <QTimer>

#include <utility>

#include "remote/servers.h"

// RM-REACH (docs/spec/remote.md). One state and one single-shot wait per server of the snapshot.
// A slot of a signal may call back in here or change the snapshot, so nothing of a server is held
// across an emit.
namespace linuxbee::remote {

struct Reach::Private {
    struct Entry {
        Server server;
        quint64 made = 0; // tells a server begun anew from the one it was
        bool notReached = false;
        bool refused = false; // its key was refused: not asked again in this run
        QPointer<QTimer> wait;
        QPointer<Check> check; // the try on its way
    };

    Reach *owner = nullptr;
    int everyMs = 60000;
    int timeoutMs = 10000;
    quint64 nextMade = 0;
    QHash<QString, Entry> entries;

    // Ends the wait and lets go of the try. Not to be called from inside the try's own signal
    // while the entry still names it.
    static void stop(Entry &entry)
    {
        if (entry.wait)
            entry.wait->stop();
        delete entry.check.data();
    }

    void forget(Entry &entry)
    {
        stop(entry);
        if (entry.wait)
            entry.wait->deleteLater();
    }

    void arm(const QString &key)
    {
        Entry &entry = entries[key];
        if (!entry.wait) {
            entry.wait = new QTimer(owner);
            entry.wait->setSingleShot(true);
            QObject::connect(entry.wait, &QTimer::timeout, owner, [this, key] { attempt(key); });
        }
        entry.wait->start(everyMs);
    }

    // One ping, the key in its body. Only an answer of Navidrome's that takes or refuses the key
    // ends the trying; anything else is waited out again.
    void attempt(const QString &key)
    {
        const auto found = entries.find(key);
        if (found == entries.end() || !found->notReached || found->refused || found->check)
            return;
        auto *check = new Check(found->server, owner);
        check->setTimeoutMs(timeoutMs);
        found->check = check;
        QObject::connect(check, &Check::finished, owner,
            [this, key, check](bool ok, bool keyRefused, const QString &) {
                const auto entry = entries.find(key);
                if (entry == entries.end() || entry->check != check)
                    return;
                entry->check.clear();
                check->deleteLater();
                if (ok || keyRefused)
                    owner->answered(key, keyRefused);
                else
                    arm(key);
            });
        check->start();
    }
};

Reach::Reach(QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->owner = this;
}

Reach::~Reach()
{
    for (Private::Entry &entry : d->entries)
        d->forget(entry);
    delete d;
}

void Reach::setServers(const QList<Server> &servers)
{
    QHash<QString, Private::Entry> next;
    for (const Server &server : servers) {
        const auto held = d->entries.constFind(server.key);
        if (held != d->entries.constEnd() && held->server.address == server.address
            && held->server.apiKey == server.apiKey) {
            next.insert(server.key, *held); // as it was: its state and its wait stay
        } else {
            Private::Entry entry;
            entry.server = server;
            entry.made = ++d->nextMade;
            next.insert(server.key, entry);
        }
    }
    QStringList cleared;
    for (auto old = d->entries.begin(); old != d->entries.end(); ++old) {
        const auto now = next.constFind(old.key());
        if (now != next.constEnd() && now->made == old->made)
            continue;
        d->forget(*old);
        if (old->notReached)
            cleared.append(old.key());
    }
    d->entries = std::move(next);
    for (const QString &key : std::as_const(cleared))
        emit changed(key, false);
}

void Reach::setEveryMs(int ms)
{
    if (ms > 0)
        d->everyMs = ms;
}

void Reach::setTimeoutMs(int ms)
{
    if (ms > 0)
        d->timeoutMs = ms;
}

void Reach::noAnswer(const QString &serverKey)
{
    const auto entry = d->entries.find(serverKey);
    if (entry == d->entries.end() || entry->notReached)
        return;
    entry->notReached = true;
    if (!entry->refused)
        d->arm(serverKey);
    emit changed(serverKey, true);
}

void Reach::answered(const QString &serverKey, bool refusedKey)
{
    const auto entry = d->entries.find(serverKey);
    if (entry == d->entries.end())
        return;
    const bool was = entry->notReached;
    const bool refusedBefore = entry->refused;
    const quint64 made = entry->made;
    entry->notReached = false;
    entry->refused = refusedBefore || refusedKey;
    const bool refused = entry->refused;
    Private::stop(*entry);
    if (!was) {
        if (refused && !refusedBefore)
            emit keyRefused(serverKey);
        return;
    }
    emit changed(serverKey, false);
    // The listener may have taken the server out, begun it anew, or found it not reached again.
    const auto now = d->entries.constFind(serverKey);
    if (now == d->entries.constEnd() || now->made != made || now->notReached)
        return;
    if (!refused)
        emit back(serverKey);
    else if (!refusedBefore)
        emit keyRefused(serverKey);
}

bool Reach::notReached(const QString &serverKey) const
{
    const auto entry = d->entries.constFind(serverKey);
    return entry != d->entries.constEnd() && entry->notReached;
}

}
