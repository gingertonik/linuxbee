#include "remote/plays.h"

#include "remote/remote_p.h"

#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimer>
#include <QVariant>

#include <atomic>
#include <memory>
#include <optional>

// RM-PLAYS: docs/spec/remote.md. A counted play is written to its server's queue (the `pending`
// table of <remoteData>/<key>/remote.db) before anything else is done with it, then sent. The API
// key is in the form body of every request (RM-AUTH, RM-SECRET) and in no other place; no request
// is made to a server that is not in the snapshot, or whose key was refused (RM-AUTH).
//
// Which thread touches which member: every member of Private is touched by the owner's thread
// only (the window's); no thread of its own is made here. A database connection is made for one
// call and gone before it returns (never held), so a sync writing the same file is never held up
// longer than the busy wait below.
namespace linuxbee::remote {

namespace {

std::atomic<int> nextConnection { 0 };

constexpr int kBusyMs = 2000; // the wait for a writer of remote.db, in a call of this file
constexpr qint64 kAnswerCap = 64 * 1024; // a scrobble's answer is a few bytes: more is not read

const QString kIdColumns
    = QStringLiteral("albumId, album, albumArtist, disc, track, title"); // the keys of a re-match

bool safeKey(const QString &key)
{
    return !key.isEmpty() && key != QLatin1String(".") && key != QLatin1String("..")
        && !key.contains(QLatin1Char('/')) && !key.contains(QLatin1Char('\\'));
}

bool sameServer(const Server &a, const Server &b)
{
    return a.key == b.key && a.address == b.address && a.apiKey == b.apiKey;
}

// One row of the queue, with the keys it can be matched again by.
struct Row {
    qint64 seq = 0;
    QString songId;
    qint64 timeMs = 0;
    bool kept = false;
    QVariant albumId, album, albumArtist, disc, track, title;
};

// A connection to one server's remote.db for the length of one call.
class Db {
public:
    // create: make the folder and the file when they are not there (an enqueue); otherwise a file
    // that is not there is not made.
    Db(const QString &path, bool create)
        : m_name(QStringLiteral("linuxbee-remote-plays-%1").arg(nextConnection.fetch_add(1)))
    {
        if (!create && !QFileInfo::exists(path))
            return;
        if (create && !QFileInfo::exists(path)) {
            const QString folder = QFileInfo(path).absolutePath();
            QStringList madeHere;
            for (QString up = folder; !QFileInfo::exists(up); up = QFileInfo(up).absolutePath())
                madeHere.prepend(up);
            if (!QDir().mkpath(folder))
                return;
            for (const QString &made : std::as_const(madeHere))
                QFile::setPermissions(
                    made, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            QFile made(path);
            if (made.open(QIODevice::WriteOnly))
                made.close();
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        QSqlDatabase conn = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name);
        conn.setDatabaseName(path);
        conn.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(kBusyMs));
        m_added = true;
        m_ok = conn.open();
        if (m_ok && create) {
            QSqlQuery make(conn);
            m_ok = make.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS pending (seq INTEGER PRIMARY KEY AUTOINCREMENT, "
                "songId TEXT NOT NULL, timeMs INTEGER NOT NULL, albumId TEXT, album TEXT, "
                "albumArtist TEXT, disc INTEGER, track INTEGER, title TEXT, kept INTEGER NOT NULL "
                "DEFAULT 0)"));
        }
    }
    ~Db()
    {
        if (!m_added)
            return;
        {
            QSqlDatabase conn = QSqlDatabase::database(m_name, false);
            if (conn.isOpen())
                conn.close();
        }
        QSqlDatabase::removeDatabase(m_name);
    }
    Db(const Db &) = delete;
    Db &operator=(const Db &) = delete;

    bool ok() const { return m_ok; }
    QSqlDatabase db() const { return QSqlDatabase::database(m_name, false); }

private:
    QString m_name;
    bool m_added = false;
    bool m_ok = false;
};

QList<Row> readRows(const Db &handle)
{
    QList<Row> rows;
    if (!handle.ok())
        return rows;
    QSqlQuery query(handle.db());
    if (!query.exec(QStringLiteral("SELECT seq, songId, timeMs, kept, ") + kIdColumns
            + QStringLiteral(" FROM pending ORDER BY seq")))
        return rows; // no table yet: nothing is waiting
    while (query.next()) {
        Row row;
        row.seq = query.value(0).toLongLong();
        row.songId = query.value(1).toString();
        row.timeMs = query.value(2).toLongLong();
        row.kept = query.value(3).toInt() != 0;
        row.albumId = query.value(4);
        row.album = query.value(5);
        row.albumArtist = query.value(6);
        row.disc = query.value(7);
        row.track = query.value(8);
        row.title = query.value(9);
        rows.append(row);
    }
    return rows;
}

bool catalogueHoldsSongs(const Db &handle)
{
    QSqlQuery query(handle.db());
    return query.exec(QStringLiteral("SELECT 1 FROM songs LIMIT 1")) && query.next();
}

bool runWith(const Db &handle, const QString &sql, const QList<QVariant> &values)
{
    QSqlQuery query(handle.db());
    if (!query.prepare(sql))
        return false;
    for (const QVariant &value : values)
        query.addBindValue(value);
    return query.exec();
}

// The ids of the songs matching `where`, bound to `values`: how many there are, and the first.
int songsMatching(
    const Db &handle, const QString &where, const QList<QVariant> &values, QString *first)
{
    QSqlQuery query(handle.db());
    if (!query.prepare(QStringLiteral("SELECT id FROM songs WHERE ") + where))
        return 0;
    for (const QVariant &value : values)
        query.addBindValue(value);
    if (!query.exec())
        return 0;
    int count = 0;
    while (query.next()) {
        if (count++ == 0 && first)
            *first = query.value(0).toString();
    }
    return count;
}

bool hasText(const QVariant &value)
{
    return !value.isNull() && !value.toString().isEmpty();
}

enum class Found { Same, Again, Missing };

// RM-PLAYS, a vanished id: the id as it is; else by (album id, disc, track); else by (album, album
// artist, disc, track, title). A match is taken only when exactly one song fits: a play is never
// sent for a song that may be another.
Found lookFor(const Db &handle, Row *row)
{
    if (songsMatching(handle, QStringLiteral("id = ?"), { row->songId }, nullptr) > 0)
        return Found::Same;
    QString id;
    if (hasText(row->albumId)
        && songsMatching(handle, QStringLiteral("albumId = ? AND disc IS ? AND track IS ?"),
               { row->albumId, row->disc, row->track }, &id)
            == 1) {
        row->songId = id;
        return Found::Again;
    }
    if (hasText(row->album) && hasText(row->title)
        && songsMatching(handle,
               QStringLiteral("album IS ? AND albumArtist IS ? AND disc IS ? AND track IS ? AND "
                              "title IS ?"),
               { row->album, row->albumArtist, row->disc, row->track, row->title }, &id)
            == 1) {
        row->songId = id;
        return Found::Again;
    }
    return Found::Missing;
}

enum class Answer { Ok, Refused, Other };

// What a scrobble's reply came to. RM-AUTH: error 40 to 44 is a key that is not taken.
Answer classify(QNetworkReply *reply, bool unreadable)
{
    const QNetworkReply::NetworkError failure = reply->error();
    const QByteArray body = reply->readAll();
    if (unreadable)
        return Answer::Other;
    QJsonParseError parsed;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parsed);
    const QJsonObject top = document.object().value(QStringLiteral("subsonic-response")).toObject();
    if (parsed.error == QJsonParseError::NoError && !top.isEmpty()) {
        const QString status = top.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("failed")) {
            const int code = top.value(QStringLiteral("error"))
                                 .toObject()
                                 .value(QStringLiteral("code"))
                                 .toInt();
            return code >= 40 && code <= 44 ? Answer::Refused : Answer::Other;
        }
        if (status == QLatin1String("ok") && failure == QNetworkReply::NoError)
            return Answer::Ok;
    }
    return Answer::Other;
}

}

struct Plays::Private {
    Plays *owner = nullptr;
    QString remoteData;
    std::function<QDateTime()> now;
    QNetworkAccessManager network;
    QList<Server> servers;
    int timeoutMs = 10000;
    int retryMs = 30000;
    QHash<QString, qint64> startOf; // by path: when the entry became current, or its last pass

    struct State {
        bool sending = false; // a submission of this server is on its way
        QPointer<QNetworkReply> reply; // that one
        QPointer<QNetworkReply> nowPlaying;
        QPointer<QTimer> retry; // the wait before the same row is sent again
        std::optional<Server> refused; // the key (as snapshotted) that this server refused
        int keptSeen = 0; // the count notSent last said
    };
    QHash<QString, State> states;
    bool closing = false; // the destructor is running: answers to what it aborts are not acted on

    QString dbPath(const QString &key) const
    {
        return remoteData + QLatin1Char('/') + key + QStringLiteral("/remote.db");
    }
    qint64 nowMs() const { return now().toMSecsSinceEpoch(); }
    std::optional<Server> serverFor(const QString &key) const
    {
        for (const Server &server : servers) {
            if (server.key == key)
                return server;
        }
        return std::nullopt;
    }
    bool isRefused(const QString &key, const Server &server)
    {
        const State &state = states[key];
        return state.refused && sameServer(*state.refused, server);
    }

    void lose(const QString &key); // let go of what is on its way to a server
    void trackChanged(const QString &path);
    void counted(const QString &path);
    void skipped(const QString &path);
    void enqueue(const QString &key, const QString &songId, qint64 timeMs);
    void sendNext(const QString &key);
    void sendNowPlaying(const Server &server, const QString &songId);
    QNetworkReply *post(const Server &server, const QList<std::pair<QString, QString>> &params,
        std::function<void(QNetworkReply *, Answer)> done);
    void answered(
        const QString &key, qint64 seq, const QString &songId, qint64 timeMs, Answer answer);
    void say(const QString &key, int kept);
};

Plays::Plays(const QString &remoteData, std::function<QDateTime()> now, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->owner = this;
    d->remoteData = remoteData;
    d->now = std::move(now);
    d->network.setProxy(QNetworkProxy::NoProxy);
}

Plays::~Plays()
{
    d->closing = true;
    for (const QString &key : d->states.keys())
        d->lose(key);
    delete d;
}

void Plays::Private::lose(const QString &key)
{
    State &state = states[key];
    if (state.reply)
        state.reply->abort(); // its answer comes at once, as an Other, and arms the wait
    if (state.nowPlaying)
        state.nowPlaying->abort();
    if (state.retry)
        state.retry->stop();
    state.sending = false;
}

void Plays::setServers(const QList<Server> &servers)
{
    // A server that is gone or changed is let go of; one that is as it was keeps what is on its
    // way.
    const QList<Server> before = d->servers;
    d->servers = servers;
    for (const Server &old : before) {
        const std::optional<Server> now = d->serverFor(old.key);
        if (!now || !sameServer(*now, old))
            d->lose(old.key);
    }
}

void Plays::setTimeoutMs(int ms)
{
    d->timeoutMs = ms;
}

void Plays::setRetryMs(int ms)
{
    d->retryMs = ms;
}

void Plays::watch(Player *player)
{
    connect(player, &Player::trackChanged, this,
        [this](const QString &path) { d->trackChanged(path); });
    connect(player, &Player::playCounted, this, [this](const QString &path) { d->counted(path); });
    connect(player, &Player::skipCounted, this, [this](const QString &path) { d->skipped(path); });
}

void Plays::Private::trackChanged(const QString &path)
{
    const auto parsed = parseSongUri(path);
    if (!parsed)
        return; // a local path, or none: nothing at all
    if (startOf.size() > 64) { // the paths of long ago are not needed
        startOf.clear();
    }
    startOf.insert(path, nowMs());
    const std::optional<Server> server = serverFor(parsed->first);
    if (server)
        sendNowPlaying(*server, parsed->second);
}

void Plays::Private::counted(const QString &path)
{
    const auto parsed = parseSongUri(path);
    if (!parsed)
        return;
    const qint64 now = nowMs();
    const qint64 began = startOf.value(path, now);
    startOf.insert(path, now); // Repeat One: the next pass begins when this one was counted
    enqueue(parsed->first, parsed->second, began); // written before it returns
    sendNext(parsed->first);
}

void Plays::Private::skipped(const QString &path)
{
    if (!parseSongUri(path))
        return;
    startOf.insert(path, nowMs()); // only the start moves
}

void Plays::Private::enqueue(const QString &key, const QString &songId, qint64 timeMs)
{
    if (!safeKey(key))
        return;
    Db handle(dbPath(key), true);
    if (!handle.ok()) {
        qWarning().noquote() << QStringLiteral("linuxbee: a play could not be written to the queue "
                                               "of server %1; it is not sent")
                                    .arg(key);
        return;
    }
    // The keys it can be matched by again, as the catalogue has them now (none when it has not the
    // song).
    QVariant albumId, album, albumArtist, disc, track, title;
    {
        QSqlQuery look(handle.db());
        if (look.prepare(QStringLiteral("SELECT ") + kIdColumns
                + QStringLiteral(" FROM songs WHERE id = ?"))) {
            look.addBindValue(songId);
            if (look.exec() && look.next()) {
                albumId = look.value(0);
                album = look.value(1);
                albumArtist = look.value(2);
                disc = look.value(3);
                track = look.value(4);
                title = look.value(5);
            }
        }
    }
    if (!runWith(handle,
            QStringLiteral("INSERT INTO pending (songId, timeMs, ") + kIdColumns
                + QStringLiteral(") VALUES (?, ?, ?, ?, ?, ?, ?, ?)"),
            { songId, timeMs, albumId, album, albumArtist, disc, track, title }))
        qWarning().noquote() << QStringLiteral("linuxbee: a play could not be written to the queue "
                                               "of server %1; it is not sent")
                                    .arg(key);
}

void Plays::sendWaiting()
{
    // Every server of the snapshot; the queue of one not in it is kept and sends nothing.
    for (const Server &server : std::as_const(d->servers))
        d->sendNext(server.key);
}

QNetworkReply *Plays::Private::post(const Server &server,
    const QList<std::pair<QString, QString>> &params,
    std::function<void(QNetworkReply *, Answer)> done)
{
    if (!detail::addressProblem(server.address).isEmpty())
        return nullptr; // RM-ONLY, RM-HTTP: the server is not reached
    const QNetworkRequest request
        = detail::buildRequest(server.address, QStringLiteral("scrobble"), timeoutMs);
    QNetworkReply *reply = network.post(request, detail::formBody(server.apiKey, params));
    struct Flight {
        bool timedOut = false;
        bool tooBig = false;
    };
    auto flight = std::make_shared<Flight>();
    // RM-TIMEOUT: one shot for the whole answer, however the bytes come.
    auto *whole = new QTimer(reply);
    whole->setSingleShot(true);
    QObject::connect(whole, &QTimer::timeout, reply, [flight, reply] {
        flight->timedOut = true;
        reply->abort();
    });
    whole->start(timeoutMs);
    QObject::connect(
        reply, &QNetworkReply::downloadProgress, reply, [flight, reply](qint64 got, qint64 total) {
            if (got > kAnswerCap || total > kAnswerCap) {
                flight->tooBig = true;
                reply->abort();
            }
        });
    QObject::connect(
        reply, &QNetworkReply::finished, owner, [flight, reply, done = std::move(done)] {
            reply->deleteLater();
            done(reply, classify(reply, flight->timedOut || flight->tooBig));
        });
    return reply;
}

void Plays::Private::sendNowPlaying(const Server &server, const QString &songId)
{
    State &state = states[server.key];
    if (isRefused(server.key, server))
        return;
    if (state.nowPlaying) // a stale now-playing is worth nothing
        state.nowPlaying->abort();
    const QString key = server.key;
    QNetworkReply *reply = post(server,
        { { QStringLiteral("id"), songId },
            { QStringLiteral("submission"), QStringLiteral("false") } },
        [this, key, server](QNetworkReply *, Answer answer) {
            if (closing)
                return;
            if (answer == Answer::Refused)
                states[key].refused = server; // RM-AUTH: asked nothing more
        });
    state.nowPlaying = reply; // never queued, never sent again
}

void Plays::Private::say(const QString &key, int kept)
{
    State &state = states[key];
    if (kept == state.keptSeen)
        return;
    state.keptSeen = kept;
    emit owner->notSent(key, kept);
}

void Plays::Private::sendNext(const QString &key)
{
    const std::optional<Server> server = serverFor(key);
    if (!server || !safeKey(key))
        return;
    State &state = states[key];
    if (state.sending || isRefused(key, *server))
        return;
    if (state.retry)
        state.retry->stop();
    Row chosen;
    bool found = false;
    int kept = 0;
    {
        Db handle(dbPath(key), false);
        if (!handle.ok())
            return;
        const bool looks = catalogueHoldsSongs(handle); // a catalogue with no song looks nothing up
        const QList<Row> rows = readRows(handle);
        for (Row row : rows) {
            if (found) { // the rows after the one chosen keep the mark they had
                kept += row.kept ? 1 : 0;
                continue;
            }
            if (looks) {
                const Found outcome = lookFor(handle, &row);
                if (outcome == Found::Missing) { // RM-PLAYS: kept, never sent
                    if (!row.kept)
                        runWith(handle, QStringLiteral("UPDATE pending SET kept = 1 WHERE seq = ?"),
                            { row.seq });
                    ++kept;
                    continue;
                }
                if (outcome == Found::Again)
                    runWith(handle, QStringLiteral("UPDATE pending SET songId = ? WHERE seq = ?"),
                        { row.songId, row.seq });
            }
            if (row.kept) // its song is there again
                runWith(handle, QStringLiteral("UPDATE pending SET kept = 0 WHERE seq = ?"),
                    { row.seq });
            chosen = row;
            found = true;
        }
    }
    say(key, kept);
    if (!found)
        return;
    state.sending = true;
    const qint64 seq = chosen.seq;
    const QString songId = chosen.songId;
    const qint64 timeMs = chosen.timeMs;
    QNetworkReply *reply = post(*server,
        { { QStringLiteral("id"), songId }, { QStringLiteral("time"), QString::number(timeMs) },
            { QStringLiteral("submission"), QStringLiteral("true") } },
        [this, key, seq, songId, timeMs](QNetworkReply *which, Answer answer) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            answered(key, seq, songId, timeMs, answer);
        });
    state.reply = reply;
    if (!reply) { // not reached at all: the same row again, after the wait
        state.sending = false;
        if (!state.retry) {
            state.retry = new QTimer(owner);
            state.retry->setSingleShot(true);
            QObject::connect(state.retry, &QTimer::timeout, owner, [this, key] { sendNext(key); });
        }
        state.retry->start(retryMs);
    }
}

void Plays::Private::answered(
    const QString &key, qint64 seq, const QString &songId, qint64 timeMs, Answer answer)
{
    State &state = states[key];
    state.sending = false;
    state.reply.clear();
    if (answer == Answer::Ok) {
        {
            Db handle(dbPath(key), false);
            if (handle.ok())
                runWith(handle, QStringLiteral("DELETE FROM pending WHERE seq = ?"), { seq });
        }
        emit owner->sent(key, songId, timeMs);
        sendNext(key);
        return;
    }
    if (answer == Answer::Refused) { // RM-AUTH: nothing more is asked; the queue is kept
        if (const std::optional<Server> server = serverFor(key))
            state.refused = *server;
        return;
    }
    // No answer, or one that is not an ok: the same row again after the wait, unchanged.
    if (!state.retry) {
        state.retry = new QTimer(owner);
        state.retry->setSingleShot(true);
        QObject::connect(state.retry, &QTimer::timeout, owner, [this, key] { sendNext(key); });
    }
    state.retry->start(retryMs);
}

QList<PendingPlay> Plays::waiting(const QString &serverKey) const
{
    QList<PendingPlay> out;
    if (!safeKey(serverKey))
        return out;
    Db handle(d->dbPath(serverKey), false);
    for (const Row &row : readRows(handle))
        out.append({ row.songId, row.timeMs, row.kept });
    return out;
}

int Plays::keptCount(const QString &serverKey) const
{
    int kept = 0;
    for (const PendingPlay &play : waiting(serverKey))
        kept += play.kept ? 1 : 0;
    return kept;
}

QString Plays::notSentWords(int count)
{
    if (count <= 0)
        return { };
    if (count == 1)
        return tr("1 play could not be sent: its song is no longer on the server");
    return tr("%1 plays could not be sent: their songs are no longer on the server").arg(count);
}

}
