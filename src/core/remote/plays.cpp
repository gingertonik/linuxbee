#include "remote/plays.h"

#include "remote/remote_p.h"

#include <QDateTime>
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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>

// RM-PLAYS, RM-RATE: docs/spec/remote.md. A counted play, a rating or a Love is written to its
// server's queue (the `pending` table of <remoteData>/<key>/remote.db) before anything else is done
// with it, then sent, all in one order. The API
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

// RM-PLAYS (round 3): no connection waits for another writer of remote.db on the window's thread: a
// write that cannot be made gives up at once and is tried again later. Only the last write, when
// the owner is destroyed, waits this long.
constexpr int kLastWriteBusyMs = 2000;
constexpr qint64 kDayMs
    = 24 * 60 * 60 * 1000; // RM-PLAYS: a time further ahead than this is impossible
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

// RM-PLAYS (round 2): a time of 0 or less, or more than a day after now, is kept and never sent.
bool impossibleTime(qint64 timeMs, qint64 nowMs)
{
    return timeMs <= 0 || timeMs > nowMs + kDayMs;
}

// scheme, host, port and path, a trailing "/" aside: what makes two addresses one server.
QString addressKey(const QUrl &address)
{
    QString path = address.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    const int defaultPort = address.scheme().toLower() == QLatin1String("https") ? 443 : 80;
    return address.scheme().toLower() + QStringLiteral("://") + address.host().toLower()
        + QLatin1Char(':') + QString::number(address.port(defaultPort)) + path;
}

// What a row of the queue is (its `kind`). The numbers are on disk. A change's `value` is the
// stars (0 to 5) or, for Love, 0 or 1.
enum Kind { Play = 0, Rating = 1, Love = 2 };

// One row of the queue, with the keys it can be matched again by.
struct Row {
    qint64 seq = 0;
    QString songId;
    qint64 timeMs = 0;
    bool kept = false;
    QVariant albumId, album, albumArtist, disc, track, title;
    int kind = Play;
    int value = 0;
};

// Whether the queue of this file has the columns of a change. False only when it was seen to lack
// one (a queue made before RM-RATE): a file that could not be asked is taken to have them, so that
// a change is never read as a play.
bool queueHasKinds(const QSqlDatabase &db)
{
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("PRAGMA table_info(pending)")))
        return true;
    bool kind = false;
    bool value = false;
    while (query.next()) {
        const QString name = query.value(1).toString();
        kind = kind || name == QLatin1String("kind");
        value = value || name == QLatin1String("value");
    }
    return kind && value;
}

// A queue made before RM-RATE gains the columns. A file that is held or read-only refuses; its
// plays are still read and sent, and the next open tries again.
void addKindColumns(const QSqlDatabase &db)
{
    if (!db.tables().contains(QStringLiteral("pending")) || queueHasKinds(db))
        return;
    QSqlQuery(db).exec(
        QStringLiteral("ALTER TABLE pending ADD COLUMN kind INTEGER NOT NULL DEFAULT 0"));
    QSqlQuery(db).exec(
        QStringLiteral("ALTER TABLE pending ADD COLUMN value INTEGER NOT NULL DEFAULT 0"));
}

// A connection to one server's remote.db for the length of one call.
class Db {
public:
    // create: make the folder and the file when they are not there (an enqueue); otherwise a file
    // that is not there is not made. busyMs: how long a statement waits for another writer; 0 is
    // not at all.
    Db(const QString &path, bool create, int busyMs = 0)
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
        conn.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(busyMs));
        m_added = true;
        m_ok = conn.open();
        if (m_ok && create) {
            QSqlQuery make(conn);
            m_ok = make.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS pending (seq INTEGER PRIMARY KEY AUTOINCREMENT, "
                "songId TEXT NOT NULL, timeMs INTEGER NOT NULL, albumId TEXT, album TEXT, "
                "albumArtist TEXT, disc INTEGER, track INTEGER, title TEXT, kept INTEGER NOT NULL "
                "DEFAULT 0, kind INTEGER NOT NULL DEFAULT 0, value INTEGER NOT NULL DEFAULT 0)"));
            if (m_ok)
                m_ok = QSqlQuery(conn).exec(
                    QStringLiteral("CREATE TABLE IF NOT EXISTS queue_for (address TEXT NOT NULL)"));
            if (m_ok)
                m_ok = QSqlQuery(conn).exec(QStringLiteral(
                    "CREATE TABLE IF NOT EXISTS carried (donor TEXT PRIMARY KEY, last INTEGER NOT "
                    "NULL)"));
        }
        if (m_ok)
            addKindColumns(conn);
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

QString selectRows(const QSqlDatabase &db)
{
    return QStringLiteral("SELECT seq, songId, timeMs, kept, ") + kIdColumns
        + (queueHasKinds(db) ? QStringLiteral(", kind, value") : QStringLiteral(", 0, 0"))
        + QStringLiteral(" FROM pending");
}

Row rowFrom(const QSqlQuery &query)
{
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
    row.kind = query.value(10).toInt();
    row.value = query.value(11).toInt();
    return row;
}

// An impossible time keeps a play apart. A change's time is never sent, so it is not asked.
bool badTime(const Row &row, qint64 nowMs)
{
    return row.kind == Play && impossibleTime(row.timeMs, nowMs);
}

QList<Row> readRows(const Db &handle)
{
    QList<Row> rows;
    if (!handle.ok())
        return rows;
    QSqlQuery query(handle.db());
    if (!query.exec(selectRows(handle.db()) + QStringLiteral(" ORDER BY seq")))
        return rows; // no table yet: nothing is waiting
    while (query.next())
        rows.append(rowFrom(query));
    return rows;
}

// At most `limit` rows after `after`, oldest first: a send reads only the rows it needs.
QList<Row> readRowsAfter(const Db &handle, qint64 after, int limit)
{
    QList<Row> rows;
    if (!handle.ok())
        return rows;
    QSqlQuery query(handle.db());
    if (!query.prepare(
            selectRows(handle.db()) + QStringLiteral(" WHERE seq > ? ORDER BY seq LIMIT ?")))
        return rows;
    query.addBindValue(after);
    query.addBindValue(limit);
    if (!query.exec())
        return rows;
    while (query.next())
        rows.append(rowFrom(query));
    return rows;
}

// RM-PLAYS (round 4): the rows the server has confirmed that are still in the file, seq to time.
// The time is kept too: a seq can be given again (rows carried in are numbered downward), and a
// row with another time is another play, neither passed over nor taken out.
using Confirmed = QHash<qint64, qint64>;

bool isConfirmed(const Confirmed &confirmed, const Row &row)
{
    const auto found = confirmed.constFind(row.seq);
    return found != confirmed.constEnd() && *found == row.timeMs;
}

// How many rows after `after` are kept because their song is gone (an impossible time and a
// confirmed row are apart).
int keptAfter(const Db &handle, qint64 after, qint64 nowMs, const Confirmed &confirmed)
{
    QSqlQuery query(handle.db());
    const QString possible = queueHasKinds(handle.db())
        ? QStringLiteral("(kind <> 0 OR (timeMs > 0 AND timeMs <= ?))")
        : QStringLiteral("(timeMs > 0 AND timeMs <= ?)");
    if (!query.prepare(
            QStringLiteral("SELECT seq, timeMs FROM pending WHERE seq > ? AND kept = 1 AND ")
            + possible))
        return 0;
    query.addBindValue(after);
    query.addBindValue(nowMs + kDayMs);
    if (!query.exec())
        return 0;
    int kept = 0;
    while (query.next()) {
        Row row;
        row.seq = query.value(0).toLongLong();
        row.timeMs = query.value(1).toLongLong();
        kept += isConfirmed(confirmed, row) ? 0 : 1;
    }
    return kept;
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
    const QSqlDatabase &db, const QString &where, const QList<QVariant> &values, QString *first)
{
    QSqlQuery query(db);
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
Found lookFor(const QSqlDatabase &db, Row *row)
{
    if (songsMatching(db, QStringLiteral("id = ?"), { row->songId }, nullptr) > 0)
        return Found::Same;
    QString id;
    // The first key that fits any song decides: one is taken, several keep the play.
    if (hasText(row->albumId)) {
        const int fits
            = songsMatching(db, QStringLiteral("albumId = ? AND disc IS ? AND track IS ?"),
                { row->albumId, row->disc, row->track }, &id);
        if (fits == 1) {
            row->songId = id;
            return Found::Again;
        }
        if (fits > 1)
            return Found::Missing;
    }
    if (hasText(row->album) && hasText(row->title)) {
        const int fits = songsMatching(db,
            QStringLiteral("album IS ? AND albumArtist IS ? AND disc IS ? AND track IS ? AND "
                           "title IS ?"),
            { row->album, row->albumArtist, row->disc, row->track, row->title }, &id);
        if (fits == 1) {
            row->songId = id;
            return Found::Again;
        }
    }
    return Found::Missing;
}

enum class Answer { Ok, Refused, Other };

// What a scrobble's reply came to. RM-AUTH: error 40 to 44 is a key that is not taken.
Answer classify(QNetworkReply *reply, bool unreadable)
{
    const QNetworkReply::NetworkError failure = reply->error();
    const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray(); // an abort closes it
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

// RM-PLAYS (round 3): server names in the order of their numbers, `n2` before `n10`: a run of
// digits is compared by its value, any other character by its code. Equal values fall back to the
// plain text, so the order is total.
bool numberOrderLess(const QString &a, const QString &b)
{
    qsizetype i = 0;
    qsizetype j = 0;
    while (i < a.size() && j < b.size()) {
        if (a.at(i).isDigit() && b.at(j).isDigit()) {
            qsizetype ie = i;
            qsizetype je = j;
            while (ie < a.size() && a.at(ie).isDigit())
                ++ie;
            while (je < b.size() && b.at(je).isDigit())
                ++je;
            QStringView runA = QStringView(a).mid(i, ie - i);
            QStringView runB = QStringView(b).mid(j, je - j);
            while (runA.size() > 1 && runA.startsWith(QLatin1Char('0')))
                runA = runA.mid(1);
            while (runB.size() > 1 && runB.startsWith(QLatin1Char('0')))
                runB = runB.mid(1);
            if (runA.size() != runB.size())
                return runA.size() < runB.size();
            if (const int by = runA.compare(runB); by != 0)
                return by < 0;
            i = ie;
            j = je;
        } else {
            if (a.at(i) != b.at(j))
                return a.at(i) < b.at(j);
            ++i;
            ++j;
        }
    }
    if (i < a.size() || j < b.size())
        return i >= a.size(); // the shorter one first
    return a < b;
}

}

namespace detail {

bool reapplyWaitingChanges(const QSqlDatabase &db, QString *error)
{
    if (!db.tables().contains(QStringLiteral("pending")) || !queueHasKinds(db))
        return true;
    QSqlQuery query(db);
    if (!query.exec(
            selectRows(db) + QStringLiteral(" WHERE kind <> 0 AND kept = 0 ORDER BY seq"))) {
        *error = query.lastError().text();
        return false;
    }
    while (query.next()) {
        Row row = rowFrom(query);
        if (lookFor(db, &row) == Found::Missing) // by its old id or the keys of a re-match
            continue;
        QSqlQuery update(db);
        const QString column
            = row.kind == Rating ? QStringLiteral("rating") : QStringLiteral("starred");
        bool wrote = update.prepare(
            QStringLiteral("UPDATE songs SET ") + column + QStringLiteral(" = ? WHERE id = ?"));
        if (wrote) {
            update.addBindValue(row.value);
            update.addBindValue(row.songId);
            wrote = update.exec();
        }
        if (!wrote) {
            *error = update.lastError().text();
            return false;
        }
    }
    return true;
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

    // A play held in memory: what a row has, until the queue takes it.
    struct Mem {
        qint64 id = 0;
        Row row;
    };
    qint64 nextMem = 0;
    QHash<QString, QString> addressKept; // by server key: the address written beside its queue

    struct State {
        bool sending = false; // a submission of this server is on its way
        QPointer<QNetworkReply> reply; // that one
        QPointer<QNetworkReply> nowPlaying;
        QPointer<QTimer> retry; // the wait before the same row is sent again
        std::optional<Server> refused; // the key (as snapshotted) that this server refused
        int keptSeen = 0; // the count notSent last said
        bool synced = false; // a sync of this server completed in this run (catalogueSynced)
        bool indexed = false; // the keys of a re-match are indexed in its catalogue
        QList<Mem> memory; // plays its queue could not take, oldest first (RM-PLAYS, round 2)
        qint64 memSending = 0; // the id of the memory play on its way, or 0
        qint64 flightSeq = 0; // the row that play was written to while on its way, or 0
        int writtenSeen = 0; // the count notWritten last said
        Confirmed confirmed; // sent and confirmed, their rows not yet taken out (round 4)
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
    void sendNext(const QString &key, bool force = false);
    void takeOut(const QString &key, int busyMs = 0);
    Confirmed confirmedOf(const QString &key) const { return states.value(key).confirmed; }
    bool flush(const QString &key, bool lastTry = false);
    bool insertHeld(const Db &handle, const State &state, qint64 *flightSeq) const;
    bool change(const QString &path, Kind kind, int value);
    void sayWritten(const QString &key);
    void rememberAddress(const QString &key);
    void carryTo(const Server &server);
    void sendNowPlaying(const Server &server, const QString &songId);
    QNetworkReply *post(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params,
        std::function<void(QNetworkReply *, Answer)> done);
    void answered(const QString &key, qint64 seq, qint64 memId, bool play, const QString &songId,
        qint64 timeMs, Answer answer);
    void say(const QString &key, int kept, bool again = false);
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
    for (const QString &key : d->states.keys()) {
        d->lose(key);
        // RM-PLAYS (round 3): the one write that waits for another writer (2 s): what is still held
        // is written if the file takes it now; what it does not is lost, and said here.
        // RM-PLAYS (round 4): the confirmed rows are taken out too. One wait, not one for each:
        // when there were plays to write, that write has waited already.
        const bool waited = !d->states[key].memory.isEmpty();
        d->flush(key, true);
        d->takeOut(key, waited ? 0 : kLastWriteBusyMs);
        if (const qsizetype held = d->states[key].memory.size(); held > 0)
            qWarning().noquote() << QStringLiteral(
                "linuxbee: %1 play(s) of server %2 were not saved and are lost")
                                        .arg(held)
                                        .arg(key);
    }
    delete d;
}

void Plays::Private::lose(const QString &key)
{
    State &state = states[key];
    if (state.reply) {
        // let go of it first: its answer, which comes at once, is then not acted on
        QPointer<QNetworkReply> flight = state.reply;
        state.reply.clear();
        flight->abort();
    }
    state.memSending = 0;
    state.flightSeq = 0;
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
    // RM-PLAYS (round 4): taken out before any carry, for every name, in the snapshot or not.
    for (const QString &key : d->states.keys())
        d->takeOut(key);
    // RM-PLAYS (round 2): the address of each server of the snapshot is written beside its queue,
    // and the plays waiting under a name no longer in it, of the same address, are carried here.
    for (const Server &server : std::as_const(d->servers)) {
        if (!safeKey(server.key))
            continue;
        if (QFileInfo::exists(d->dbPath(server.key)))
            d->rememberAddress(server.key);
        d->carryTo(server);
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
    Mem mem;
    mem.id = ++nextMem;
    mem.row.songId = songId;
    mem.row.timeMs = timeMs;
    {
        // The keys it can be matched by again, as the catalogue has them now (none when it has not
        // the song).
        Db handle(dbPath(key), false);
        if (handle.ok()) {
            QSqlQuery look(handle.db());
            if (look.prepare(QStringLiteral("SELECT ") + kIdColumns
                    + QStringLiteral(" FROM songs WHERE id = ?"))) {
                look.addBindValue(songId);
                if (look.exec() && look.next()) {
                    mem.row.albumId = look.value(0);
                    mem.row.album = look.value(1);
                    mem.row.albumArtist = look.value(2);
                    mem.row.disc = look.value(3);
                    mem.row.track = look.value(4);
                    mem.row.title = look.value(5);
                }
            }
        }
    }
    // RM-PLAYS (round 2): every play goes through memory, in its place, and the queue takes what it
    // can before this returns; one it cannot take stays there, said, and is tried at the next send.
    states[key].memory.append(mem);
    flush(key);
}

// Write what is held in memory to the queue, oldest first, all or none. True when none is left.
// RM-PLAYS (round 3): the write gives up at once when another writer holds the file, and is tried
// again at the next send, retry, sync or change; only lastTry (the destructor's) waits for it.
bool Plays::Private::flush(const QString &key, bool lastTry)
{
    State &state = states[key];
    if (state.memory.isEmpty())
        return true;
    if (state.memSending) // one is on its way from memory: it is written or dropped when it ends
        return false;
    bool wrote = false;
    {
        Db handle(dbPath(key), true, lastTry ? kLastWriteBusyMs : 0);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            qint64 flightSeq = 0; // none is on its way (asked above)
            wrote = insertHeld(handle, state, &flightSeq);
            if (!QSqlQuery(handle.db())
                    .exec(wrote ? QStringLiteral("COMMIT") : QStringLiteral("ROLLBACK")))
                wrote = false;
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (wrote) {
        state.memory.clear();
        rememberAddress(key);
    }
    sayWritten(key);
    return wrote;
}

// The plays held in memory, oldest first, into an open transaction. flightSeq is given the row of
// the one that is on its way, when one is.
bool Plays::Private::insertHeld(const Db &handle, const State &state, qint64 *flightSeq) const
{
    for (const Mem &mem : state.memory) {
        const Row &row = mem.row;
        QSqlQuery insert(handle.db());
        if (!insert.prepare(QStringLiteral("INSERT INTO pending (songId, timeMs, ") + kIdColumns
                + QStringLiteral(") VALUES (?, ?, ?, ?, ?, ?, ?, ?)")))
            return false;
        for (const QVariant &value : { QVariant(row.songId), QVariant(row.timeMs), row.albumId,
                 row.album, row.albumArtist, row.disc, row.track, row.title })
            insert.addBindValue(value);
        if (!insert.exec())
            return false;
        if (state.memSending && mem.id == state.memSending)
            *flightSeq = insert.lastInsertId().toLongLong();
    }
    return true;
}

// RM-RATE: the catalogue and the queue take a change together, or neither does. The plays held in
// memory were made before it, so they go into the file first, in the same transaction.
bool Plays::Private::change(const QString &path, Kind kind, int value)
{
    const auto parsed = parseSongUri(path);
    if (!parsed || !safeKey(parsed->first))
        return false;
    const QString key = parsed->first;
    const QString songId = parsed->second;
    {
        // looked for first, so that a refusal leaves the file as it was
        const Db look(dbPath(key), false);
        if (!look.ok()
            || songsMatching(look.db(), QStringLiteral("id = ?"), { songId }, nullptr) == 0)
            return false;
    }
    State &state = states[key];
    qint64 flightSeq = 0;
    {
        const Db handle(dbPath(key), true);
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return false;
        const QString column
            = kind == Rating ? QStringLiteral("rating") : QStringLiteral("starred");
        bool wrote = insertHeld(handle, state, &flightSeq)
            && runWith(handle,
                QStringLiteral("UPDATE songs SET ") + column + QStringLiteral(" = ? WHERE id = ?"),
                { value, songId });
        if (wrote) {
            QSqlQuery insert(handle.db());
            wrote = insert.prepare(
                QStringLiteral("INSERT INTO pending (songId, timeMs, kind, value, ") + kIdColumns
                + QStringLiteral(") SELECT id, ?, ?, ?, ") + kIdColumns
                + QStringLiteral(" FROM songs WHERE id = ?"));
            if (wrote) {
                insert.addBindValue(nowMs());
                insert.addBindValue(int(kind));
                insert.addBindValue(value);
                insert.addBindValue(songId);
                wrote = insert.exec() && insert.numRowsAffected() == 1;
            }
        }
        if (wrote)
            wrote = QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
        if (!wrote) {
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            return false;
        }
    }
    if (flightSeq != 0)
        state.flightSeq = flightSeq;
    state.memory.clear();
    rememberAddress(key);
    sayWritten(key);
    sendNext(key);
    return true;
}

void Plays::Private::sayWritten(const QString &key)
{
    if (closing) // the window is closing: what is lost is said on the error output only
        return;
    State &state = states[key];
    const int held = int(state.memory.size());
    if (held == state.writtenSeen)
        return;
    state.writtenSeen = held;
    emit owner->notWritten(key, held);
}

// RM-PLAYS (round 4): take the confirmed rows out of a queue, all or none, in one transaction (so
// a wait for another writer is one wait). A row is forgotten once it is gone.
void Plays::Private::takeOut(const QString &key, int busyMs)
{
    const auto state = states.find(key);
    if (state == states.end() || state->confirmed.isEmpty())
        return;
    const QString path = dbPath(key);
    if (!QFileInfo::exists(path)) {
        state->confirmed.clear();
        return;
    }
    Db handle(path, false, busyMs);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    bool wrote = true;
    for (auto it = state->confirmed.constBegin(); wrote && it != state->confirmed.constEnd(); ++it)
        wrote = runWith(handle, QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
            { it.key(), it.value() });
    if (wrote)
        wrote = QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
    if (wrote)
        state->confirmed.clear();
    else
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
}

// The address of a server of the snapshot, written beside its queue (once a run, when changed).
void Plays::Private::rememberAddress(const QString &key)
{
    const std::optional<Server> server = serverFor(key);
    if (!server || !safeKey(key))
        return;
    const QString address = addressKey(server->address);
    if (addressKept.value(key) == address)
        return;
    Db handle(dbPath(key), false);
    if (!handle.ok())
        return;
    if (runWith(handle,
            QStringLiteral("CREATE TABLE IF NOT EXISTS queue_for (address TEXT NOT NULL)"), { })
        && runWith(handle, QStringLiteral("DELETE FROM queue_for"), { })
        && runWith(
            handle, QStringLiteral("INSERT INTO queue_for (address) VALUES (?)"), { address }))
        addressKept.insert(key, address);
}

// RM-PLAYS (round 2): the plays waiting under a server name that is not in the snapshot, whose
// address is this server's, move into its queue, before its own, in order.
// RM-PLAYS (round 3): the receiving queue records, with the plays it takes, how far each donor was
// carried (its `carried` table), so a donor that cannot be emptied is never carried, nor sent,
// again; donors go in the order of their numbers; and the queue's own address is written at once.
void Plays::Private::carryTo(const Server &server)
{
    const QString want = addressKey(server.address);
    struct Donor {
        QString key;
        QList<Row> rows; // what its file has, then what it holds in memory
        qint64 last = 0; // the last seq of the file's rows: meant only when inFile
        bool inFile = false; // the file has rows (a carried queue's first seq may be 0)
        qsizetype fileRows = 0; // how many of rows are the file's (the rest are held in memory)
        bool memory = false;
        QHash<QString, qint64> carried; // what its own file says it took from others
    };
    QList<Donor> donors;
    QStringList names = QDir(remoteData).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(names.begin(), names.end(), numberOrderLess);
    for (const QString &name : names) {
        if (name == server.key || !safeKey(name) || serverFor(name)
            || !QFileInfo::exists(dbPath(name)))
            continue;
        Donor donor;
        donor.key = name;
        {
            Db handle(dbPath(name), false);
            if (!handle.ok())
                continue;
            QSqlQuery address(handle.db());
            if (!address.exec(QStringLiteral("SELECT address FROM queue_for LIMIT 1"))
                || !address.next() || address.value(0).toString() != want)
                continue;
            donor.rows = readRows(handle);
            QSqlQuery took(handle.db());
            if (took.exec(QStringLiteral("SELECT donor, last FROM carried"))) {
                while (took.next())
                    donor.carried.insert(took.value(0).toString(), took.value(1).toLongLong());
            }
        }
        if (!donor.rows.isEmpty()) {
            donor.inFile = true;
            donor.last = donor.rows.last().seq;
            // RM-PLAYS (round 4): a confirmed play is not carried; `last` still covers its seq.
            const Confirmed confirmed = confirmedOf(name);
            donor.rows.removeIf(
                [&confirmed](const Row &row) { return isConfirmed(confirmed, row); });
            donor.fileRows = donor.rows.size();
        }
        const auto was = states.constFind(name);
        if (was != states.constEnd()) {
            for (const Mem &mem : was->memory) {
                donor.rows.append(mem.row);
                donor.memory = true;
            }
        }
        if (donor.inFile || !donor.rows.isEmpty())
            donors.append(donor);
    }
    if (donors.isEmpty())
        return;
    bool wrote = false;
    QList<Donor> settled; // the donors whose file rows the receiving queue now has
    {
        Db handle(dbPath(server.key), true);
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return;
        // read under the lock: what this queue took from each donor already
        QHash<QString, qint64> known;
        QSqlQuery took(handle.db());
        if (took.exec(QStringLiteral("SELECT donor, last FROM carried"))) {
            while (took.next())
                known.insert(took.value(0).toString(), took.value(1).toLongLong());
        }
        // what is new: the file rows past the record, and every play held in memory
        QList<QList<Row>> fresh;
        qsizetype total = 0;
        for (const Donor &donor : std::as_const(donors)) {
            const auto seen = known.constFind(donor.key);
            QList<Row> take;
            for (qsizetype at = 0; at < donor.rows.size(); ++at) {
                const bool fromFile = at < donor.fileRows;
                if (fromFile && seen != known.constEnd() && donor.rows.at(at).seq <= *seen)
                    continue; // taken before
                take.append(donor.rows.at(at));
            }
            total += take.size();
            fresh.append(take);
        }
        qint64 first = 1;
        QSqlQuery low(handle.db());
        if (low.exec(QStringLiteral("SELECT min(seq) FROM pending")) && low.next()
            && !low.value(0).isNull())
            first = low.value(0).toLongLong();
        qint64 at = first - total;
        wrote = true;
        for (const QList<Row> &take : std::as_const(fresh)) {
            for (const Row &row : take) {
                if (!runWith(handle,
                        QStringLiteral("INSERT INTO pending (seq, songId, timeMs, kept, kind, "
                                       "value, ")
                            + kIdColumns
                            + QStringLiteral(") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
                        { at++, row.songId, row.timeMs, row.kept ? 1 : 0, row.kind, row.value,
                            row.albumId, row.album, row.albumArtist, row.disc, row.track,
                            row.title })) {
                    wrote = false;
                    break;
                }
            }
            if (!wrote)
                break;
        }
        // the record, in the same transaction: how far each donor was carried, and what the donor
        // had itself taken from others (so a queue passed on again does not take it a second time)
        auto record = [&](const QString &donor, qint64 last) {
            return runWith(handle,
                QStringLiteral("INSERT INTO carried (donor, last) VALUES (?, ?) "
                               "ON CONFLICT(donor) DO UPDATE SET last = max(last, excluded.last)"),
                { donor, last });
        };
        for (const Donor &donor : std::as_const(donors)) {
            if (!wrote)
                break;
            if (donor.inFile)
                wrote = record(donor.key, donor.last);
            for (auto it = donor.carried.constBegin(); wrote && it != donor.carried.constEnd();
                ++it) {
                // RM-PLAYS (round 4): a record that names the receiver is passed over
                if (it.key() != server.key)
                    wrote = record(it.key(), it.value());
            }
        }
        if (!QSqlQuery(handle.db())
                .exec(wrote ? QStringLiteral("COMMIT") : QStringLiteral("ROLLBACK")))
            wrote = false;
        if (!wrote)
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
    }
    if (!wrote)
        return; // nothing moved: the donors keep what they have
    rememberAddress(server.key); // at once, so this queue can be carried again in the same run
    // Only now are they taken out of their own queues (a crash between leaves a play on both: it
    // may count twice, never zero). A donor that cannot be emptied is tried again at the next
    // carry; its rows are not taken again, for the record above says they are here.
    for (const Donor &donor : std::as_const(donors)) {
        // RM-PLAYS (round 4): its rows and its own records go together or not at all: a record
        // left behind would take plays handed back later for plays it has had.
        Db handle(dbPath(donor.key), false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            bool emptied = !donor.inFile
                || runWith(
                    handle, QStringLiteral("DELETE FROM pending WHERE seq <= ?"), { donor.last });
            // a file with no `carried` table has no record to let go of
            if (emptied && handle.db().tables().contains(QStringLiteral("carried")))
                emptied = runWith(handle, QStringLiteral("DELETE FROM carried"), { });
            if (emptied)
                emptied = QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!emptied) {
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            } else if (const auto state = states.find(donor.key); state != states.end()) {
                if (donor.inFile) // their rows are gone with the rest
                    state->confirmed.removeIf(
                        [&donor](const auto &row) { return row.key() <= donor.last; });
            }
        }
        if (donor.memory) {
            states[donor.key].memory.clear();
            sayWritten(donor.key);
        }
    }
}

bool Plays::setRating(const QString &path, double stars)
{
    if (!(stars >= 0 && stars <= 5) || stars != std::floor(stars))
        return false;
    return d->change(path, Rating, int(stars));
}

bool Plays::setLoved(const QString &path, bool loved)
{
    return d->change(path, Love, loved ? 1 : 0);
}

bool Plays::setBanned(const QString &)
{
    return false; // the server has nothing to ban with
}

void Plays::sendWaiting()
{
    // Every server of the snapshot; the queue of one not in it is kept and sends nothing.
    for (const Server &server : std::as_const(d->servers))
        d->sendNext(server.key);
}

QNetworkReply *Plays::Private::post(const Server &server, const QString &endpoint,
    const QList<std::pair<QString, QString>> &params,
    std::function<void(QNetworkReply *, Answer)> done)
{
    if (!detail::addressProblem(server.address).isEmpty())
        return nullptr; // RM-ONLY, RM-HTTP: the server is not reached
    const QNetworkRequest request = detail::buildRequest(server.address, endpoint, timeoutMs);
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
    QNetworkReply *reply = post(server, QStringLiteral("scrobble"),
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

void Plays::Private::say(const QString &key, int kept, bool again)
{
    State &state = states[key];
    if (kept == state.keptSeen && !(again && kept > 0))
        return;
    state.keptSeen = kept;
    emit owner->notSent(key, kept);
}

void Plays::Private::sendNext(const QString &key, bool force)
{
    takeOut(key); // RM-PLAYS (round 4): tried again at every send, whatever comes of this one
    const std::optional<Server> server = serverFor(key);
    if (!server || !safeKey(key))
        return;
    State &state = states[key];
    flush(key); // RM-PLAYS (round 2): what the queue could not take is written at every try
    if (state.sending || isRefused(key, *server))
        return;
    if (!state.synced) // until a sync of this run has completed, its queue is sent nothing
        return;
    const bool inWait = state.retry && state.retry->isActive(); // one resend a wait
    if (inWait && !force)
        return;
    Row chosen;
    qint64 memId = 0;
    bool found = false;
    int kept = 0;
    const qint64 now = nowMs();
    {
        Db handle(dbPath(key), false);
        if (handle.ok()) {
            // a catalogue with no song looks nothing up
            const bool looks = catalogueHoldsSongs(handle);
            if (looks && !state.indexed) { // the keys of a re-match are looked up by an index
                const bool byAlbum = runWith(handle,
                    QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_album ON songs "
                                   "(albumId, disc, track)"),
                    { });
                const bool byTitle = runWith(handle,
                    QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_title ON songs "
                                   "(album, albumArtist, disc, track, title)"),
                    { });
                state.indexed = byAlbum && byTitle;
            }
            qint64 after = std::numeric_limits<qint64>::min();
            constexpr int kBatch = 16; // only the oldest rows a send needs are read
            while (!found) {
                const QList<Row> rows = readRowsAfter(handle, after, kBatch);
                for (Row row : rows) {
                    after = row.seq;
                    if (isConfirmed(state.confirmed, row)) // the server has it (round 4)
                        continue;
                    if (badTime(row, now)) // kept apart, never sent
                        continue;
                    if (looks) {
                        const Found outcome = lookFor(handle.db(), &row);
                        if (outcome == Found::Missing) { // RM-PLAYS: kept, never sent
                            if (!row.kept)
                                runWith(handle,
                                    QStringLiteral("UPDATE pending SET kept = 1 WHERE seq = ?"),
                                    { row.seq });
                            ++kept;
                            continue;
                        }
                        if (outcome == Found::Again)
                            runWith(handle,
                                QStringLiteral("UPDATE pending SET songId = ? WHERE seq = ?"),
                                { row.songId, row.seq });
                    }
                    if (row.kept) // its song is there again
                        runWith(handle, QStringLiteral("UPDATE pending SET kept = 0 WHERE seq = ?"),
                            { row.seq });
                    chosen = row;
                    found = true;
                    break;
                }
                if (rows.size() < kBatch)
                    break;
            }
            if (found) // the rows after the one chosen keep the mark they had
                kept += keptAfter(handle, chosen.seq, now, state.confirmed);
        }
    }
    say(key, kept, force);
    if (inWait)
        return;
    if (!found && !state.memory.isEmpty()) {
        // the queue has none to send: what it could not take is sent from memory, after its song is
        // looked for as a play of the file's is (RM-PLAYS, round 3): re-matched when its id has
        // gone, and neither sent nor dropped (held, to be written) when no song, or two, fit
        Db handle(dbPath(key), false);
        const bool looks = handle.ok() && catalogueHoldsSongs(handle);
        for (Mem &mem : state.memory) {
            if (impossibleTime(mem.row.timeMs, now))
                continue;
            if (looks) {
                Row row = mem.row;
                const Found outcome = lookFor(handle.db(), &row);
                if (outcome == Found::Missing)
                    continue;
                if (outcome == Found::Again)
                    mem.row.songId = row.songId;
            }
            chosen = mem.row;
            memId = mem.id;
            found = true;
            break;
        }
    }
    if (!found)
        return;
    state.sending = true;
    state.memSending = memId;
    state.flightSeq = 0;
    const qint64 seq = chosen.seq;
    const QString songId = chosen.songId;
    const qint64 timeMs = chosen.timeMs;
    QString endpoint = QStringLiteral("scrobble");
    QList<std::pair<QString, QString>> params { { QStringLiteral("id"), songId } };
    if (chosen.kind == Rating) {
        endpoint = QStringLiteral("setRating");
        params.append({ QStringLiteral("rating"), QString::number(chosen.value) });
    } else if (chosen.kind == Love) {
        endpoint = chosen.value != 0 ? QStringLiteral("star") : QStringLiteral("unstar");
    } else {
        params.append({ QStringLiteral("time"), QString::number(timeMs) });
        params.append({ QStringLiteral("submission"), QStringLiteral("true") });
    }
    const bool play = chosen.kind == Play;
    QNetworkReply *reply = post(*server, endpoint, params,
        [this, key, seq, memId, play, songId, timeMs](QNetworkReply *which, Answer answer) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            answered(key, seq, memId, play, songId, timeMs, answer);
        });
    state.reply = reply;
    if (!reply) { // not reached at all: the same row again, after the wait
        state.sending = false;
        state.memSending = 0;
        if (!state.retry) {
            state.retry = new QTimer(owner);
            state.retry->setSingleShot(true);
            QObject::connect(state.retry, &QTimer::timeout, owner, [this, key] { sendNext(key); });
        }
        state.retry->start(retryMs);
    }
}

void Plays::Private::answered(const QString &key, qint64 seq, qint64 memId, bool play,
    const QString &songId, qint64 timeMs, Answer answer)
{
    State &state = states[key];
    state.sending = false;
    state.memSending = 0;
    state.reply.clear();
    // A play sent from memory that a change has since written to the file is that row's from here.
    if (memId != 0 && state.flightSeq != 0) {
        seq = state.flightSeq;
        memId = 0;
    }
    state.flightSeq = 0;
    if (answer == Answer::Ok) {
        if (memId != 0) {
            for (qsizetype at = 0; at < state.memory.size(); ++at) {
                if (state.memory.at(at).id == memId) {
                    state.memory.removeAt(at);
                    break;
                }
            }
            sayWritten(key);
        } else {
            // RM-PLAYS (round 4): confirmed until its row is out, so it is never sent again here
            state.confirmed.insert(seq, timeMs);
            takeOut(key);
        }
        if (play)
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
    const qint64 now = d->nowMs();
    const Confirmed confirmed = d->confirmedOf(serverKey);
    for (const Row &row : readRows(handle)) {
        if (!isConfirmed(confirmed, row))
            out.append({ row.songId, row.timeMs, row.kept || badTime(row, now) });
    }
    // What is held in memory only is not in the queue, and not listed: waiting() is the file.
    return out;
}

void Plays::catalogueSynced(const QString &serverKey)
{
    d->states[serverKey].synced = true;
    d->sendNext(serverKey, true);
    // RM-PLAYS (round 3): plays still held are said again after the sync's own words, whether or
    // not the count changed (a server out of the snapshot is not sent to, and is said all the same)
    if (const qsizetype held = d->states[serverKey].memory.size(); held > 0)
        emit notWritten(serverKey, int(held));
}

int Plays::keptCount(const QString &serverKey) const
{
    int kept = 0;
    if (!safeKey(serverKey))
        return kept;
    Db handle(d->dbPath(serverKey), false);
    const qint64 now = d->nowMs();
    const Confirmed confirmed = d->confirmedOf(serverKey);
    for (const Row &row : readRows(handle)) { // an impossible time is apart
        if (!isConfirmed(confirmed, row))
            kept += row.kept && !badTime(row, now) ? 1 : 0;
    }
    return kept;
}

QString Plays::notWrittenWords(int count)
{
    if (count <= 0)
        return { };
    if (count == 1)
        return tr("1 play could not be saved: it is sent when the server answers, and lost if "
                  "linuxBee closes first");
    return tr("%1 plays could not be saved: they are sent when the server answers, and lost if "
              "linuxBee closes first")
        .arg(count);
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
