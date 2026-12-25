#include "remote/plays.h"

#include "remote/remote_p.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSysInfo>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>

// RM-PLAYS, RM-RATE, RM-LISTS: docs/spec/remote.md. A counted play, a rating, a Love or a list edit
// is written to its server's queue (the `pending` table of <remoteData>/<key>/remote.db) before
// anything else is done with it, then sent, all in one order. The API key is in the form body of
// every request (RM-AUTH, RM-SECRET) and in no other place; no request is made to a server that is
// not in the snapshot, or whose key was refused (RM-AUTH).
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
// RM-LISTS: a list's answers give the whole list back, and are read as far as a sync reads them.
constexpr qint64 kListAnswerCap = qint64(16) * 1024 * 1024;
constexpr int kGone = 70; // the server's error for a thing it does not have
constexpr int kMissingParameter = 10; // its errors that no second try changes
constexpr int kNotAllowed = 50;
// RM-LISTS: any other answer that is no ok is asked for this often, then the edit is not taken: one
// edit never holds the plays and changes behind it for good.
constexpr int kListTries = 3;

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
// stars (0 to 5) or, for Love, 0 or 1. A list row (RM-LISTS) has its own columns.
enum Kind { Play = 0, Rating = 1, Love = 2, ListReplace = 3, ListDelete = 4, ListNew = 5 };

bool isListKind(int kind)
{
    return kind == ListReplace || kind == ListDelete || kind == ListNew;
}

const QString kListColumns = QStringLiteral("listId, listName, listSongs, listChanged");

// One row of the queue, with the keys it can be matched again by.
struct Row {
    qint64 seq = 0;
    QString songId;
    qint64 timeMs = 0;
    bool kept = false;
    QVariant albumId, album, albumArtist, disc, track, title;
    QVariant mbid; // RM-MBID: the recording's id; nothing when the song had none
    int kind = Play;
    int value = 0;
    // of a list row: the songs are a JSON array of ids; listChanged is the list's `changed` the
    // edit began from
    QVariant listId, listName, listSongs, listChanged;
    QStringList gone; // of a list row chosen to be sent: its songs that are nowhere
    // RM-LISTS (round 3): the list the edit began from, [name, songs]; nothing in a row made before
    QVariant listBase;
    std::optional<QString> baseName; // of a row chosen to be sent: that name,
    QStringList baseSongs, baseSongsNow; // and its songs, by the ids then and by those now
    QString songRows; // of a row chosen to be sent: its songs with their keys
    int tries = 0; // of a list row: how often its answer was no ok, as the file has it
    QJsonObject seen; // of a list row on its way: the server's list, as the last look gave it
    bool sentAgain = false; // of a copy on its way: an earlier send of it may have been taken
};

// The names of the columns of this file's queue; empty when it could not be asked.
QStringList queueColumns(const QSqlDatabase &db)
{
    QStringList names;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("PRAGMA table_info(pending)")))
        return names;
    while (query.next())
        names.append(query.value(1).toString());
    return names;
}

// Whether the queue of this file has the columns of a change. False only when it was seen to lack
// one (a queue made before RM-RATE): a file that could not be asked is taken to have them, so that
// a change is never read as a play.
bool queueHasKinds(const QSqlDatabase &db)
{
    const QStringList names = queueColumns(db);
    return names.isEmpty()
        || (names.contains(QLatin1String("kind")) && names.contains(QLatin1String("value")));
}

// The same for the columns of a list row (RM-LISTS): a queue made before has none, and no list row.
bool queueHasLists(const QSqlDatabase &db)
{
    const QStringList names = queueColumns(db);
    return names.isEmpty()
        || (names.contains(QLatin1String("listId")) && names.contains(QLatin1String("listName"))
            && names.contains(QLatin1String("listSongs"))
            && names.contains(QLatin1String("listChanged")));
}

// The same for the list an edit began from (RM-LISTS, round 3).
bool queueHasBase(const QSqlDatabase &db)
{
    return queueColumns(db).contains(QLatin1String("listBase"));
}

// A queue made before gains the columns it lacks. A file that is held or read-only refuses; its
// rows are still read and sent, and the next open tries again.
void addQueueColumns(const QSqlDatabase &db)
{
    if (!db.tables().contains(QStringLiteral("pending")))
        return;
    const QStringList names = queueColumns(db);
    if (names.isEmpty())
        return;
    const std::pair<const char *, const char *> wanted[]
        = { { "kind", "INTEGER NOT NULL DEFAULT 0" }, { "value", "INTEGER NOT NULL DEFAULT 0" },
              { "listId", "TEXT" }, { "listName", "TEXT" }, { "listSongs", "TEXT" },
              { "listChanged", "TEXT" }, { "listBase", "TEXT" }, { "tries", "INTEGER" } };
    for (const auto &[name, type] : wanted) {
        if (!names.contains(QLatin1String(name)))
            QSqlQuery(db).exec(QStringLiteral("ALTER TABLE pending ADD COLUMN %1 %2")
                    .arg(QLatin1String(name), QLatin1String(type)));
    }
}

// RM-MBID: the recording id the catalogue has for a song; nothing when it has not the song, or
// when no open has brought its file up yet (the column is then not there).
QVariant recordingOf(const QSqlDatabase &db, const QString &songId)
{
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("SELECT mbid FROM songs WHERE id = ?")))
        return { };
    query.addBindValue(songId);
    if (!query.exec() || !query.next())
        return { };
    return query.value(0);
}

bool hasText(const QVariant &value)
{
    return !value.isNull() && !value.toString().isEmpty();
}

// RM-MBID: the recording id of the queue's row `seq`, inside the transaction that wrote the row. A
// row with none writes nothing, so a queue no open has brought up yet takes it as before. A queue
// that lacks the column and is given an id (a carry from a newer file) gains it in the same
// transaction: the id is never dropped. False when the file refused.
bool keepRecording(const QSqlDatabase &db, qint64 seq, const QVariant &mbid)
{
    if (!hasText(mbid))
        return true;
    if (!queueColumns(db).contains(QLatin1String("mbid"))
        && !QSqlQuery(db).exec(QStringLiteral("ALTER TABLE pending ADD COLUMN mbid TEXT")))
        return false;
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("UPDATE pending SET mbid = ? WHERE seq = ?")))
        return false;
    query.addBindValue(mbid);
    query.addBindValue(seq);
    return query.exec() && query.numRowsAffected() == 1;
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
                "DEFAULT 0, kind INTEGER NOT NULL DEFAULT 0, value INTEGER NOT NULL DEFAULT 0, "
                "listId TEXT, listName TEXT, listSongs TEXT, listChanged TEXT, listBase TEXT, "
                "tries INTEGER, mbid TEXT)"));
            if (m_ok)
                m_ok = QSqlQuery(conn).exec(
                    QStringLiteral("CREATE TABLE IF NOT EXISTS queue_for (address TEXT NOT NULL)"));
            if (m_ok)
                m_ok = QSqlQuery(conn).exec(QStringLiteral(
                    "CREATE TABLE IF NOT EXISTS carried (donor TEXT PRIMARY KEY, last INTEGER NOT "
                    "NULL)"));
        }
        if (m_ok)
            addQueueColumns(conn);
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
        + QStringLiteral(", ")
        + (queueHasLists(db) ? kListColumns : QStringLiteral("NULL, NULL, NULL, NULL"))
        + (queueHasBase(db) ? QStringLiteral(", listBase") : QStringLiteral(", NULL"))
        + (queueColumns(db).contains(QLatin1String("tries")) ? QStringLiteral(", tries")
                                                             : QStringLiteral(", NULL"))
        + (queueColumns(db).contains(QLatin1String("mbid")) ? QStringLiteral(", mbid")
                                                            : QStringLiteral(", NULL"))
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
    row.listId = query.value(12);
    row.listName = query.value(13);
    row.listSongs = query.value(14);
    row.listChanged = query.value(15);
    row.listBase = query.value(16);
    row.tries = query.value(17).toInt();
    row.mbid = query.value(18);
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

enum class Found { Same, Again, Missing };

// RM-PLAYS, a vanished id: the id as it is; else by the recording id (RM-MBID), when exactly one
// song has it; else by (album id, disc, track); else by (album, album artist, disc, track, title).
// A match is taken only when exactly one song fits: a play is never sent for a song that may be
// another.
Found lookFor(const QSqlDatabase &db, Row *row)
{
    if (songsMatching(db, QStringLiteral("id = ?"), { row->songId }, nullptr) > 0)
        return Found::Same;
    QString id;
    // RM-MBID: the same recording on an album and on a compilation is two songs with one id, so
    // several decide nothing, and the album's keys are tried.
    if (hasText(row->mbid)
        && songsMatching(db, QStringLiteral("mbid = ?"), { row->mbid }, &id) == 1) {
        row->songId = id;
        return Found::Again;
    }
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

// The songs of a list row, each with the keys it can be matched again by (RM-PLAYS, a vanished id):
// a JSON array of ids, or of [id, albumId, album, albumArtist, disc, track, title]. Nothing when
// the text is not that (the row is then not sent: an unreadable row must not empty a list on the
// server).
std::optional<QList<Row>> songRowsOf(const QVariant &text)
{
    const QJsonDocument document = QJsonDocument::fromJson(text.toString().toUtf8());
    if (!document.isArray())
        return std::nullopt;
    QList<Row> songs;
    const QJsonArray entries = document.array();
    for (const QJsonValue &value : entries) {
        Row song;
        if (value.isString()) {
            song.songId = value.toString();
        } else {
            const QJsonArray keys = value.toArray();
            if (keys.size() != 7 || !keys.at(0).isString())
                return std::nullopt;
            song.songId = keys.at(0).toString();
            song.albumId = keys.at(1).toVariant();
            song.album = keys.at(2).toVariant();
            song.albumArtist = keys.at(3).toVariant();
            song.disc = keys.at(4).toVariant();
            song.track = keys.at(5).toVariant();
            song.title = keys.at(6).toVariant();
        }
        songs.append(song);
    }
    return songs;
}

QStringList idsOf(const QList<Row> &songs)
{
    QStringList ids;
    for (const Row &song : songs)
        ids.append(song.songId);
    return ids;
}

std::optional<QStringList> songsOf(const QVariant &text)
{
    const std::optional<QList<Row>> songs = songRowsOf(text);
    return songs ? std::optional(idsOf(*songs)) : std::nullopt;
}

QString songsText(const QStringList &ids)
{
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(ids)).toJson(QJsonDocument::Compact));
}

QJsonArray songRowsJson(const QList<Row> &songs)
{
    QJsonArray entries;
    for (const Row &song : songs) {
        QJsonArray keys { song.songId };
        for (const QVariant &key :
            { song.albumId, song.album, song.albumArtist, song.disc, song.track, song.title })
            keys.append(key.isNull() ? QJsonValue() : QJsonValue::fromVariant(key));
        entries.append(keys);
    }
    return entries;
}

QString songRowsText(const QList<Row> &songs)
{
    return QString::fromUtf8(QJsonDocument(songRowsJson(songs)).toJson(QJsonDocument::Compact));
}

// RM-LISTS (round 3): the list an edit began from, as a row holds it.
QString baseText(const QString &name, const QList<Row> &songs)
{
    return QString::fromUtf8(
        QJsonDocument(QJsonArray { name, songRowsJson(songs) }).toJson(QJsonDocument::Compact));
}

// Its name and songs; nothing when the text is not that.
std::optional<std::pair<QString, QList<Row>>> baseOf(const QVariant &text)
{
    const QJsonArray parts = QJsonDocument::fromJson(text.toString().toUtf8()).array();
    if (parts.size() != 2 || !parts.at(0).isString() || !parts.at(1).isArray())
        return std::nullopt;
    const std::optional<QList<Row>> songs = songRowsOf(
        QString::fromUtf8(QJsonDocument(parts.at(1).toArray()).toJson(QJsonDocument::Compact)));
    if (!songs)
        return std::nullopt;
    return std::pair(parts.at(0).toString(), *songs);
}

// These songs with their keys, as the catalogue has them now. *held is false when it lacks one.
// False when the file refused.
bool readSongRows(
    const QSqlDatabase &db, const QStringList &ids, QList<Row> *songs, bool *held = nullptr)
{
    QSqlQuery query(db);
    if (!query.prepare(
            QStringLiteral("SELECT ") + kIdColumns + QStringLiteral(" FROM songs WHERE id = ?")))
        return false;
    for (const QString &id : ids) {
        query.addBindValue(id);
        if (!query.exec())
            return false;
        Row song;
        song.songId = id;
        if (query.next()) {
            song.albumId = query.value(0);
            song.album = query.value(1);
            song.albumArtist = query.value(2);
            song.disc = query.value(3);
            song.track = query.value(4);
            song.title = query.value(5);
        } else if (held) {
            *held = false;
        }
        songs->append(song);
    }
    return true;
}

// RM-LISTS: the ids to send for these songs: each as it is while the catalogue has it, else matched
// again as a play is. One that is neither keeps its old id, which is also added to *gone.
QStringList matchedAgain(const QSqlDatabase &db, QList<Row> songs, QStringList *gone = nullptr)
{
    QSqlQuery there(db);
    const bool asks = there.prepare(QStringLiteral("SELECT 1 FROM songs WHERE id = ?"));
    for (Row &song : songs) {
        there.addBindValue(song.songId);
        if (asks && there.exec() && there.next())
            continue;
        if (lookFor(db, &song) == Found::Missing && gone)
            gone->append(song.songId);
    }
    return idsOf(songs);
}

// The catalogue's list is made to hold these songs under this name. A list it does not have is not
// made.
bool showList(
    const QSqlDatabase &db, const QString &listId, const QString &name, const QStringList &songIds)
{
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("UPDATE playlists SET name = ? WHERE id = ?")))
        return false;
    query.addBindValue(name);
    query.addBindValue(listId);
    if (!query.exec())
        return false;
    if (query.numRowsAffected() == 0)
        return true;
    if (!query.prepare(QStringLiteral("DELETE FROM playlist_songs WHERE playlistId = ?")))
        return false;
    query.addBindValue(listId);
    if (!query.exec())
        return false;
    if (!query.prepare(QStringLiteral(
            "INSERT INTO playlist_songs (playlistId, position, songId) VALUES (?, ?, ?)")))
        return false;
    for (qsizetype at = 0; at < songIds.size(); ++at) {
        query.addBindValue(listId);
        query.addBindValue(int(at));
        query.addBindValue(songIds.at(at));
        if (!query.exec())
            return false;
    }
    return true;
}

bool hideList(const QSqlDatabase &db, const QString &listId)
{
    for (const QString &sql : { QStringLiteral("DELETE FROM playlists WHERE id = ?"),
             QStringLiteral("DELETE FROM playlist_songs WHERE playlistId = ?") }) {
        QSqlQuery query(db);
        if (!query.prepare(sql))
            return false;
        query.addBindValue(listId);
        if (!query.exec())
            return false;
    }
    return true;
}

enum class Answer { Ok, Refused, Other };

// RM-LISTS: why the server does not get a list row.
enum class NotTaken { Changed, Gone, Refused, SongsGone, Hidden, CameShort };

// A reply given up: its end is not heard (RM-REACH).
const char *const kLetGo = "letGo";

void letGo(QNetworkReply *reply)
{
    reply->setProperty(kLetGo, true);
    reply->abort();
}

// What a reply came to. RM-AUTH: error 40 to 44 is a key that is not taken. `top` is given the
// server's answer, when it is one.
Answer classify(QNetworkReply *reply, bool unreadable, QJsonObject *answer)
{
    const QNetworkReply::NetworkError failure = reply->error();
    const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray(); // an abort closes it
    if (unreadable)
        return Answer::Other;
    QJsonParseError parsed;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parsed);
    const QJsonObject top = document.object().value(QStringLiteral("subsonic-response")).toObject();
    if (parsed.error == QJsonParseError::NoError && !top.isEmpty()) {
        *answer = top;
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
        if (row.kind == ListReplace || row.kind == ListDelete) { // RM-LISTS: never re-matched
            const std::optional<QList<Row>> songs = songRowsOf(row.listSongs);
            bool shown = true;
            if (row.kind == ListDelete)
                shown = hideList(db, row.listId.toString());
            else if (songs)
                shown = showList(
                    db, row.listId.toString(), row.listName.toString(), matchedAgain(db, *songs));
            if (!shown) {
                *error = db.lastError().isValid() ? db.lastError().text()
                                                  : QStringLiteral("a waiting list edit");
                return false;
            }
            continue;
        }
        if (row.kind != Rating && row.kind != Love) // a new list is not in the catalogue yet
            continue;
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
        qint64 listSeq = 0; // the list row on its way, or 0: it is not replaced
        // RM-LISTS (round 4): the `changed` the server gave for an edit, by list, until the file
        // has it: an edit that began from one of `before` begins from `now`.
        struct Moved {
            QSet<QString> before;
            QString now;
            QString base; // (round 3) the list the server then has
        };
        QHash<QString, Moved> moved;
        QHash<qint64, int> listTries; // by row: how often its answer was no ok
        QHash<qint64, qint64> songsSent; // seq to time: replacements whose songs were sent
        QSet<qint64> lookedFor; // copies with no ok, looked for once since their last send
        // RM-LISTS (round 2): each list as it was last written in this run, with every `changed`
        // it had before that. A sync that read it before the write can still store it afterwards.
        struct Written {
            QSet<QString> before;
            QString changed; // empty when the server's was not read
            QString name;
            QStringList songs;
            bool deleted = false;
        };
        QHash<QString, Written> written;
        void wrote(const Row &row, const QString &changed)
        {
            Written &list = written[row.listId.toString()];
            if (!list.changed.isEmpty())
                list.before.insert(list.changed);
            list.before.insert(row.listChanged.toString());
            list.before.remove(changed);
            list.changed = changed;
            list.name = row.listName.toString();
            list.songs = songsOf(row.listSongs).value_or(QStringList());
            list.deleted = row.kind == ListDelete;
        }
        void note(const QString &listId, const QString &began, const QString &changed,
            const QString &base)
        {
            Moved &at = moved[listId];
            at.before.insert(at.now.isEmpty() ? began : at.now);
            at.before.insert(began);
            // (N8A-LOCKS) what we last wrote: a row may hold it since `moved` was taken out
            if (const auto last = written.constFind(listId);
                last != written.constEnd() && !last->changed.isEmpty())
                at.before.insert(last->changed);
            at.before.remove(changed);
            at.now = changed;
            at.base = base;
        }
        // (round 3) the list a waiting row began from, a write of ours since minded
        QVariant baseFrom(const Row &row) const
        {
            const auto found = moved.constFind(row.listId.toString());
            return found != moved.constEnd() && found->before.contains(row.listChanged.toString())
                ? QVariant(found->base)
                : row.listBase;
        }
        QString from(const QString &listId, const QString &changed) const
        {
            const auto found = moved.constFind(listId);
            if (found != moved.constEnd() && found->before.contains(changed))
                return found->now;
            const auto list = written.constFind(listId);
            return list != written.constEnd() && !list->changed.isEmpty()
                    && list->before.contains(changed)
                ? list->changed
                : changed;
        }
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
    using Done = std::function<void(QNetworkReply *, Answer, const QJsonObject &)>;
    QNetworkReply *post(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params, Done done, qint64 cap = kAnswerCap);
    void waitThenSend(const QString &key);
    bool editList(const QString &key, const QString &listId, Kind kind, const QString &name,
        const QStringList &songIds, QString *error);
    void sendList(const Server &server, const Row &row);
    void postList(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params,
        std::function<void(Answer, const QJsonObject &)> then);
    void sendNewList(const Server &server, const Row &row);
    void lookAtList(const Server &server, const Row &row, int count);
    bool cameShort(const QString &key, const Row &row, const QJsonObject &list) const;
    void lookForCopies(const Server &server, const Row &row, qsizetype shortBy);
    int triesOf(const QString &key, const Row &row) const
    {
        return std::max(row.tries, states.value(key).listTries.value(row.seq));
    }
    void countTry(const QString &key, const Row &row, int tries);
    void refuseList(const QString &key, const Row &row, bool songsThere);
    void writeAnswered(
        const Server &server, const Row &row, const QJsonObject &top, bool songsThere);
    void writeList(const Server &server, const Row &row, qsizetype held);
    void updateList(const Server &server, const Row &row, qsizetype held);
    void listTaken(const QString &key, const Row &row, const QString &changed,
        qsizetype shortBy = 0, const QString &shortWords = QString());
    void listNotTaken(const QString &key, const Row &row, NotTaken why,
        const QJsonObject &theirs = QJsonObject());
    void nameNotTaken(const QString &key, const Row &row);
    bool keepShort(const QString &key, Row *row, const QString &changed, const QString &serverName,
        const QStringList &shown, QString *words);
    void listAnswered(
        const QString &key, const Row &row, const QJsonObject &top, bool songsThere = false);
    void renameNext(
        const Server &server, const Row &row, const QString &changed, const QString &name);
    void showWritten(const QString &key);
    void carryKept(const QString &donor, const QString &receiver);
    void listWaits(const QString &key);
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
        letGo(flight);
    }
    state.memSending = 0;
    state.flightSeq = 0;
    state.listSeq = 0;
    if (state.nowPlaying)
        letGo(state.nowPlaying);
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
            mem.row.mbid = recordingOf(handle.db(), songId);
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
        const qint64 seq = insert.lastInsertId().toLongLong();
        if (!keepRecording(handle.db(), seq, row.mbid))
            return false;
        if (state.memSending && mem.id == state.memSending)
            *flightSeq = seq;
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
                wrote = insert.exec() && insert.numRowsAffected() == 1
                    && keepRecording(handle.db(), insert.lastInsertId().toLongLong(),
                        recordingOf(handle.db(), songId));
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
    if (state == states.end() || (state->confirmed.isEmpty() && state->moved.isEmpty()))
        return;
    const QString path = dbPath(key);
    if (!QFileInfo::exists(path)) {
        state->confirmed.clear();
        state->moved.clear();
        return;
    }
    Db handle(path, false, busyMs);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    bool wrote = true;
    for (auto it = state->confirmed.constBegin(); wrote && it != state->confirmed.constEnd(); ++it)
        wrote = runWith(handle, QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
            { it.key(), it.value() });
    // RM-LISTS (round 4): the catalogue's list, and the edits waiting behind the one sent
    const bool hasBase = queueHasBase(handle.db());
    const bool shows = handle.db().tables().contains(QStringLiteral("playlists"));
    for (auto it = state->moved.constBegin(); wrote && it != state->moved.constEnd(); ++it) {
        for (const QString &before : it->before) {
            wrote = wrote
                && (!shows
                    || runWith(handle,
                        QStringLiteral(
                            "UPDATE playlists SET changed = ? WHERE id = ? AND changed = ?"),
                        { it->now, it.key(), before }))
                && runWith(handle,
                    QStringLiteral("UPDATE pending SET listChanged = ? WHERE listId = ? AND "
                                   "listChanged = ?"),
                    { it->now, it.key(), before });
            wrote = wrote
                && (!hasBase
                    || runWith(handle,
                        QStringLiteral(
                            "UPDATE pending SET listBase = ? WHERE listId = ? AND listChanged = ?"),
                        { it->base, it.key(), it->now }));
        }
    }
    if (wrote)
        wrote = QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
    if (wrote) {
        state->confirmed.clear();
        state->moved.clear();
    } else {
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
    }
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

// RM-LISTS (round 2): the kept versions of a server added again under another name move to it, in
// one transaction over both files, so never twice and never lost.
void Plays::Private::carryKept(const QString &donor, const QString &receiver)
{
    {
        const Db look(dbPath(donor), false);
        QSqlQuery any(look.db());
        if (!look.ok() || !any.exec(QStringLiteral("SELECT 1 FROM kept_lists LIMIT 1"))
            || !any.next())
            return;
    }
    const Db handle(dbPath(receiver), true);
    if (!handle.ok()
        || !runWith(handle, QStringLiteral("ATTACH DATABASE ? AS donor"), { dbPath(donor) }))
        return;
    if (!QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    const bool wrote
        = runWith(handle,
              QStringLiteral("CREATE TABLE IF NOT EXISTS main.kept_lists (seq INTEGER PRIMARY KEY "
                             "AUTOINCREMENT, playlistId TEXT, name TEXT, songs TEXT)"),
              { })
        && runWith(handle,
            QStringLiteral("INSERT INTO main.kept_lists (playlistId, name, songs) SELECT "
                           "playlistId, name, songs FROM donor.kept_lists ORDER BY seq"),
            { })
        && runWith(handle, QStringLiteral("DELETE FROM donor.kept_lists"), { })
        && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
    if (!wrote)
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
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
        carryKept(name, server.key);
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
            for (Row &row : donor.rows) { // RM-LISTS: a `changed` not yet written
                if (isListKind(row.kind)) {
                    row.listBase = was->baseFrom(row);
                    row.listChanged = was->from(row.listId.toString(), row.listChanged.toString());
                }
            }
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
        if (!queueHasBase(handle.db())) { // it could not be given the column: tried again later
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            return;
        }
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
                const qint64 seq = at++;
                if (!runWith(handle,
                        QStringLiteral("INSERT INTO pending (seq, songId, timeMs, kept, kind, "
                                       "value, ")
                            + kIdColumns + QStringLiteral(", ") + kListColumns
                            + QStringLiteral(", listBase) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, "
                                             "?, ?, ?, ?, ?, ?)"),
                        { seq, row.songId.isEmpty() ? QStringLiteral("") : row.songId, row.timeMs,
                            row.kept ? 1 : 0, row.kind, row.value, row.albumId, row.album,
                            row.albumArtist, row.disc, row.track, row.title, row.listId,
                            row.listName, row.listSongs, row.listChanged, row.listBase })
                    || !keepRecording(handle.db(), seq, row.mbid)) {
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

bool Plays::replacePlaylist(const QString &serverKey, const QString &playlistId,
    const QString &name, const QStringList &songIds, QString *error)
{
    return d->editList(serverKey, playlistId, ListReplace, name, songIds, error);
}

bool Plays::deletePlaylist(const QString &serverKey, const QString &playlistId, QString *error)
{
    return d->editList(serverKey, playlistId, ListDelete, QString(), { }, error);
}

bool Plays::copyToServer(const QString &serverKey, const QString &name,
    const QList<LibraryTrack> &tracks, int *unmatched, QString *error)
{
    auto fail = [error](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    if (unmatched)
        *unmatched = int(tracks.size());
    const QString none = tr("None of these songs is on Navidrome.");
    const QString notSaved = tr("The playlist change could not be saved.");
    if (name.trimmed().isEmpty())
        return fail(tr("A playlist needs a name."));
    if (!safeKey(serverKey) || !QFileInfo::exists(d->dbPath(serverKey)))
        return fail(none);
    Private::State &state = d->states[serverKey];
    qint64 flightSeq = 0;
    {
        const Db handle(d->dbPath(serverKey), true);
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return fail(notSaved);
        auto undo = [&](const QString &words) {
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            return fail(words);
        };
        // by (album, disc, track); a missing disc is 1
        using Place = std::pair<QString, std::pair<int, int>>;
        QHash<Place, QList<std::pair<QString, QString>>> songs; // id and album artist
        QSqlQuery query(handle.db());
        if (!query.exec(QStringLiteral("SELECT id, album, disc, track, albumArtist FROM songs")))
            return undo(notSaved);
        while (query.next()) {
            const int disc = query.value(2).toInt();
            songs[{ query.value(1).toString(), { disc > 0 ? disc : 1, query.value(3).toInt() } }]
                .append({ query.value(0).toString(), query.value(4).toString() });
        }
        query.finish();
        QStringList ids;
        int missed = 0;
        for (const LibraryTrack &track : tracks) {
            auto text = [&track](const QString &field) {
                return track.tags.fields.value(field).value(0);
            };
            auto number = [&text](const QString &field) {
                return text(field).section(QLatin1Char('/'), 0, 0).trimmed().toInt();
            };
            const QString album = text(QStringLiteral("Album"));
            const int disc = number(QStringLiteral("Disc#"));
            const int at = number(QStringLiteral("Track#"));
            const QString artist = text(QStringLiteral("Album Artist")).trimmed();
            QStringList fits;
            const auto there = songs.value({ album, { disc > 0 ? disc : 1, at } });
            for (const auto &[id, albumArtist] : there) {
                // two albums of one name: the album artist decides, when both sides have one
                if (artist.isEmpty() || albumArtist.trimmed().isEmpty()
                    || artist.compare(albumArtist.trimmed(), Qt::CaseInsensitive) == 0)
                    fits.append(id);
            }
            if (!album.isEmpty() && at > 0 && fits.size() == 1)
                ids.append(fits.first());
            else
                ++missed;
        }
        if (unmatched)
            *unmatched = missed;
        if (ids.isEmpty())
            return undo(none);
        QList<Row> rows;
        const bool wrote = readSongRows(handle.db(), ids, &rows)
            && d->insertHeld(handle, state, &flightSeq)
            && runWith(handle,
                QStringLiteral("INSERT INTO pending (songId, timeMs, kind, ") + kListColumns
                    + QStringLiteral(") VALUES ('', ?, ?, '', ?, ?, '')"),
                { d->nowMs(), int(ListNew), name, songRowsText(rows) })
            && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
        if (!wrote)
            return undo(notSaved);
    }
    if (flightSeq != 0)
        state.flightSeq = flightSeq;
    state.memory.clear();
    d->rememberAddress(serverKey);
    d->sayWritten(serverKey);
    d->sendNext(serverKey);
    return true;
}

QList<Plays::KeptList> Plays::keptLists(const QString &serverKey) const
{
    QList<KeptList> kept;
    if (!safeKey(serverKey))
        return kept;
    const Db handle(d->dbPath(serverKey), false);
    if (!handle.ok())
        return kept;
    QSqlQuery query(handle.db());
    if (!query.exec(QStringLiteral("SELECT playlistId, name, songs FROM kept_lists ORDER BY seq")))
        return kept; // no table yet: none is kept
    while (query.next())
        kept.append({ query.value(0).toString(), query.value(1).toString(),
            songsOf(query.value(2)).value_or(QStringList()) });
    return kept;
}

QString Plays::keptListName(const QString &name)
{
    return tr("%1 (edited on %2, not sent)").arg(name, QSysInfo::machineHostName());
}

void Plays::sendWaiting()
{
    // Every server of the snapshot; the queue of one not in it is kept and sends nothing.
    for (const Server &server : std::as_const(d->servers))
        d->sendNext(server.key);
}

QNetworkReply *Plays::Private::post(const Server &server, const QString &endpoint,
    const QList<std::pair<QString, QString>> &params, Done done, qint64 cap)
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
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply,
        [flight, reply, cap](qint64 got, qint64 total) {
            if (got > cap || total > cap) {
                flight->tooBig = true;
                reply->abort();
            }
        });
    // RM-LISTS (round 3): at these a broken server's answer counts; at a check it is none
    const bool write = endpoint == QLatin1String("createPlaylist")
        || endpoint == QLatin1String("updatePlaylist")
        || endpoint == QLatin1String("deletePlaylist");
    QObject::connect(reply, &QNetworkReply::finished, owner,
        [flight, reply, write, done = std::move(done), plays = owner, key = server.key] {
            reply->deleteLater();
            QJsonObject top;
            const Answer answer = classify(reply, flight->timedOut || flight->tooBig, &top);
            // RM-LISTS (round 2): an answer too long or unreadable is an answer, and so is a plain
            // HTTP error that will not mend itself. A timeout, a cut and the rest are none.
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool refusal = status >= 400 && status < 500 && status != 401 && status != 403
                && status != 408 && status != 429;
            const bool unreadable
                = status >= 200 && status < 300 && reply->error() == QNetworkReply::NoError;
            const bool broken = write && status >= 500 && status < 600;
            if (top.isEmpty()
                && (flight->tooBig || (!flight->timedOut && (refusal || unreadable || broken))))
                top.insert(QStringLiteral("answered"), true);
            // RM-REACH: what was heard, read before `done` acts on it. Navidrome's answer has a
            // status of its own; none is no status at all, out of time, or a gateway's.
            const bool navidrome = !top.value(QStringLiteral("status")).toString().isEmpty();
            const bool none = !navidrome && !flight->tooBig
                && (flight->timedOut || status == 0 || (status >= 502 && status <= 504)
                    || reply->error() == QNetworkReply::TimeoutError
                    || reply->error() == QNetworkReply::OperationCanceledError);
            const bool heard = !reply->property(kLetGo).toBool() && (navidrome || none);
            done(reply, answer, top);
            if (heard)
                emit plays->heard(key, navidrome, answer == Answer::Refused);
        });
    return reply;
}

void Plays::Private::sendNowPlaying(const Server &server, const QString &songId)
{
    State &state = states[server.key];
    if (isRefused(server.key, server))
        return;
    if (state.nowPlaying) // a stale now-playing is worth nothing
        letGo(state.nowPlaying);
    const QString key = server.key;
    QNetworkReply *reply = post(server, QStringLiteral("scrobble"),
        { { QStringLiteral("id"), songId },
            { QStringLiteral("submission"), QStringLiteral("false") } },
        [this, key, server](QNetworkReply *, Answer answer, const QJsonObject &) {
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
    bool songsGone = false; // of the list row chosen: it is not sent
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
                // (no such column until an open has brought the file up: tried again then)
                const bool byRecording = runWith(handle,
                    QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_mbid ON songs (mbid)"),
                    { });
                state.indexed = byAlbum && byTitle && byRecording;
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
                    if (row.kind < Play || row.kind > ListNew) // not a kind known here
                        continue;
                    if (isListKind(row.kind)) { // RM-LISTS: no time check
                        const std::optional<QList<Row>> songs = songRowsOf(row.listSongs);
                        if (!songs)
                            continue;
                        const QStringList ids
                            = looks ? matchedAgain(handle.db(), *songs, &row.gone) : idsOf(*songs);
                        QList<Row> now = *songs;
                        for (qsizetype i = 0; i < now.size(); ++i)
                            now[i].songId = ids.at(i);
                        row.songRows = songRowsText(now);
                        row.listSongs = songsText(ids);
                        if (const auto base = baseOf(state.baseFrom(row))) {
                            row.baseName = base->first;
                            row.baseSongs = idsOf(base->second);
                            row.baseSongsNow
                                = looks ? matchedAgain(handle.db(), base->second) : row.baseSongs;
                        }
                        // a copy goes short of them, unless none would be left
                        songsGone = !row.gone.isEmpty()
                            && (row.kind != ListNew || row.gone.size() == ids.size());
                        chosen = row;
                        found = true;
                        break;
                    }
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
    if (songsGone) // the server would drop them, and say nothing
        return listNotTaken(key, chosen, NotTaken::SongsGone);
    state.sending = true;
    state.memSending = memId;
    state.flightSeq = 0;
    if (isListKind(chosen.kind)) {
        state.listSeq = chosen.seq;
        sendList(*server, chosen);
        return;
    }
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
        [this, key, seq, memId, play, songId, timeMs](
            QNetworkReply *which, Answer answer, const QJsonObject &) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            answered(key, seq, memId, play, songId, timeMs, answer);
        });
    state.reply = reply;
    if (!reply) { // not reached at all: the same row again, after the wait
        state.sending = false;
        state.memSending = 0;
        waitThenSend(key);
    }
}

void Plays::Private::waitThenSend(const QString &key)
{
    State &state = states[key];
    if (!state.retry) {
        state.retry = new QTimer(owner);
        state.retry->setSingleShot(true);
        QObject::connect(state.retry, &QTimer::timeout, owner, [this, key] { sendNext(key); });
    }
    state.retry->start(retryMs);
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
    waitThenSend(key);
}

// One request of a list row. A refused key and no answer are dealt with here; `then` gets an ok,
// or an answer of the server's that is not one.
void Plays::Private::postList(const Server &server, const QString &endpoint,
    const QList<std::pair<QString, QString>> &params,
    std::function<void(Answer, const QJsonObject &)> then)
{
    const QString key = server.key;
    if (isRefused(key, server)) { // RM-AUTH: refused meanwhile (a now-playing): asked nothing more
        states[key].sending = false;
        states[key].listSeq = 0;
        return;
    }
    QNetworkReply *reply = post(
        server, endpoint, params,
        [this, key, server, then = std::move(then)](
            QNetworkReply *which, Answer answer, const QJsonObject &top) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            State &state = states[key];
            state.reply.clear();
            if (answer == Answer::Refused) { // RM-AUTH: nothing more is asked; the queue is kept
                state.sending = false;
                state.listSeq = 0;
                state.refused = server;
                return;
            }
            then(answer, top);
        },
        kListAnswerCap);
    State &state = states[key];
    state.reply = reply;
    if (!reply) { // not reached at all: the same row again, after the wait
        state.sending = false;
        state.listSeq = 0;
        waitThenSend(key);
    }
}

namespace {

// The ids of the lists of this name in a getPlaylists answer. (round 3) Another user's public
// list of the name is not ours.
QStringList namedLists(const QJsonArray &all, const QString &name)
{
    QStringList ids;
    for (const QJsonValue &each : all) {
        const QJsonObject list = each.toObject();
        if (list.value(QStringLiteral("name")).toString() == name
            && !list.value(QStringLiteral("readonly")).toBool())
            ids.append(list.value(QStringLiteral("id")).toVariant().toString());
    }
    return ids;
}

bool isGone(const QJsonObject &top)
{
    return top.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt()
        == kGone;
}

}

namespace {

QStringList entriesOf(const QJsonObject &list)
{
    QStringList ids;
    const QJsonArray entries = list.value(QStringLiteral("entry")).toArray();
    for (const QJsonValue &entry : entries)
        ids.append(entry.toObject().value(QStringLiteral("id")).toVariant().toString());
    return ids;
}

// Whether the server's list is the one this row asks for.
bool isAsAsked(const QJsonObject &list, const Row &row)
{
    return list.value(QStringLiteral("name")).toString() == row.listName.toString()
        && entriesOf(list) == songsOf(row.listSongs).value_or(QStringList());
}

}

namespace {

// RM-LISTS (round 3): whether the server's list is still the one the edit began from. `changed`
// alone does not tell: Navidrome moves it neither when songs are hidden or shown again, nor when a
// list is put in another order on its own page, nor when a song is given another's id; and the
// catalogue may show the owner's version under the `changed` of someone else's. A row made before
// round 3 has no such list: it is not sent, and its version is kept.
bool isAsBegun(const QJsonObject &list, const Row &row)
{
    if (!row.baseName) // it cannot be told what the owner saw
        return false;
    const QStringList shown = entriesOf(list);
    return list.value(QStringLiteral("name")).toString() == *row.baseName
        && (shown == row.baseSongs || shown == row.baseSongsNow);
}

// The server's list has the songs asked for under the name the edit began from: the first request
// of a rename was taken and its answer lost.
bool isHalfRenamed(const QJsonObject &list, const Row &row)
{
    return row.baseName && *row.baseName != row.listName.toString()
        && list.value(QStringLiteral("name")).toString() == *row.baseName
        && entriesOf(list) == songsOf(row.listSongs).value_or(QStringList());
}

QString baseOfAnswer(const QString &name, const Row &row)
{
    return baseText(name, songRowsOf(row.songRows).value_or(QList<Row>()));
}

}

void Plays::Private::listWaits(const QString &key)
{
    states[key].sending = false;
    states[key].listSeq = 0;
    waitThenSend(key);
}

// An answer that is not an ok, or none. With no answer the row is sent again after the wait, as a
// play is. A server that answered and will not take it (not allowed; or anything else, kListTries
// times) does not get it: the row leaves the queue, a version kept and said.
void Plays::Private::listAnswered(
    const QString &key, const Row &row, const QJsonObject &top, bool songsThere)
{
    if (top.isEmpty())
        return listWaits(key);
    const int code
        = top.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
    const int tries = triesOf(key, row) + 1;
    if (code == kNotAllowed || code == kMissingParameter || tries >= kListTries)
        return refuseList(key, row, songsThere);
    countTry(key, row, tries);
    listWaits(key);
}

void Plays::Private::countTry(const QString &key, const Row &row, int tries)
{
    states[key].listTries.insert(row.seq, tries);
    // a file that is held refuses: the tries are then counted in this run
    const Db handle(dbPath(key), false);
    if (handle.ok())
        runWith(handle, QStringLiteral("UPDATE pending SET tries = ? WHERE seq = ? AND timeMs = ?"),
            { tries, row.seq, row.timeMs });
}

// The server will not take it. The tries are spent in this run whatever the file does, so a
// refusal that cannot be written down yet is never followed by another write.
void Plays::Private::refuseList(const QString &key, const Row &row, bool songsThere)
{
    states[key].listTries.insert(row.seq, kListTries);
    if (songsThere) // (round 3) only the new name is refused
        return nameNotTaken(key, row);
    listNotTaken(key, row, NotTaken::Refused, row.seen);
}

// An answer to a write that is not an ok. (N8A-LOCKS) After the third the server is looked at
// once more, at once, by the same path: it may have taken the write and failed after. Where that
// path would write again, it refuses (writeList, updateList).
void Plays::Private::writeAnswered(
    const Server &server, const Row &row, const QJsonObject &top, bool songsThere)
{
    const int code
        = top.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
    if (top.isEmpty() || code == kNotAllowed || code == kMissingParameter
        || triesOf(server.key, row) + 1 < kListTries)
        return listAnswered(server.key, row, top, songsThere);
    countTry(server.key, row, kListTries);
    Row next = row;
    next.tries = kListTries;
    sendList(server, next);
}

// RM-LISTS: a replacement or a delete is sent only once getPlaylist shows the list's `changed` is
// the one the edit began from. (N8A-LOCKS) getPlaylist is the last look: only it shows a list put
// in another order. Before a replacement getPlaylists is asked first: getPlaylist leaves out the
// songs whose files are missing just then, getPlaylists counts them.
void Plays::Private::sendList(const Server &server, const Row &row)
{
    if (row.kind == ListNew)
        return sendNewList(server, row);
    if (row.kind == ListDelete)
        return lookAtList(server, row, -1);
    const QString key = server.key;
    postList(server, QStringLiteral("getPlaylists"), { },
        [this, key, server, row](Answer answer, const QJsonObject &top) {
            const QJsonValue lists = top.value(QStringLiteral("playlists"));
            if (answer != Answer::Ok || !lists.isObject())
                return listAnswered(key, row, top);
            int count = -1; // not there, or not told
            const QJsonArray all = lists.toObject().value(QStringLiteral("playlist")).toArray();
            for (const QJsonValue &each : all) {
                const QJsonObject list = each.toObject();
                if (list.value(QStringLiteral("id")).toVariant().toString()
                    == row.listId.toString())
                    count = list.value(QStringLiteral("songCount")).toInt(-1);
            }
            lookAtList(server, row, count);
        });
}

// Every decision is made on this answer. count: getPlaylists' songCount, or -1.
void Plays::Private::lookAtList(const Server &server, const Row &row, int count)
{
    const QString key = server.key;
    const QString listId = row.listId.toString();
    postList(server, QStringLiteral("getPlaylist"), { { QStringLiteral("id"), listId } },
        [this, key, server, row, listId, count](Answer answer, const QJsonObject &top) {
            if (answer != Answer::Ok && isGone(top))
                return listNotTaken(key, row, NotTaken::Gone);
            const QJsonObject list = top.value(QStringLiteral("playlist")).toObject();
            const QString changed = list.value(QStringLiteral("changed")).toString();
            // a `changed` that cannot be read is no check: the server's list stays
            if (answer != Answer::Ok || list.value(QStringLiteral("id")).toString() != listId
                || changed.isEmpty())
                return listAnswered(key, row, top);
            Row seen = row;
            seen.seen = list;
            if (changed != states[key].from(listId, row.listChanged.toString())) {
                // the server has this very list: an edit whose answer was lost
                const bool asked = row.kind == ListReplace && isAsAsked(list, row);
                if (asked || (row.kind == ListReplace && isHalfRenamed(list, row))) {
                    // (N8A-LOCKS, round 2) not if it counts more songs than it shows and the
                    // owner changed them: one they took out may be in it still, its file missing
                    const QStringList songs = songsOf(row.listSongs).value_or(QStringList());
                    const bool songsChanged
                        = !row.baseName || (songs != row.baseSongs && songs != row.baseSongsNow);
                    if (songsChanged && count > entriesOf(list).size())
                        return listNotTaken(key, row, NotTaken::Hidden, list);
                    if (asked)
                        return listTaken(key, row, changed);
                    return renameNext(server, seen, changed, *row.baseName);
                }
                return listNotTaken(key, row,
                    cameShort(key, row, list) ? NotTaken::CameShort : NotTaken::Changed, list);
            }
            if (list.value(QStringLiteral("readonly")).toBool())
                return listNotTaken(key, row, NotTaken::Refused, list);
            const bool asBegun = isAsBegun(list, row);
            if (row.kind == ListDelete)
                return asBegun ? writeList(server, seen, 0)
                               : listNotTaken(key, row, NotTaken::Changed, list);
            // (N8A-LOCKS) only the name is left: no song is written, so none can be taken out
            if (isHalfRenamed(list, row)
                && row.baseSongs == songsOf(row.listSongs).value_or(QStringList())) {
                seen.listChanged = changed;
                return updateList(server, seen, 0);
            }
            if (count < 0) // cannot be told: not written
                return listAnswered(key, seen, top);
            const qsizetype held = entriesOf(list).size();
            if (count > held)
                return listNotTaken(key, row, NotTaken::Hidden, list);
            if (!asBegun)
                return listNotTaken(key, row, NotTaken::Changed, list);
            writeList(server, seen, held);
        });
}

// (N8A-LOCKS, round 2) Whether the list has the songs sent in this run, in their order, less
// some. That may be our write come out short or someone else's removal, and nobody can tell: the
// row ends as a conflict does, and only the words differ.
bool Plays::Private::cameShort(const QString &key, const Row &row, const QJsonObject &list) const
{
    if (row.kind != ListReplace)
        return false;
    const State state = states.value(key);
    if (!state.songsSent.contains(row.seq) || state.songsSent.value(row.seq) != row.timeMs)
        return false;
    const QString name = list.value(QStringLiteral("name")).toString();
    if (name != row.listName.toString() && (!row.baseName || name != *row.baseName))
        return false;
    const QStringList sent = songsOf(row.listSongs).value_or(QStringList());
    const QStringList shown = entriesOf(list);
    if (shown.size() >= sent.size())
        return false;
    qsizetype at = 0;
    for (const QString &id : shown) {
        while (at < sent.size() && sent.at(at) != id)
            ++at;
        if (at++ >= sent.size())
            return false;
    }
    return true;
}

// RM-LISTS, Copy to Navidrome: made once. The lists of this name the server has before the first
// send are written to the row (`listChanged`), then it is sent. At a later send of the same row, a
// list of this name that was not among them is this one: its answer was lost.
void Plays::Private::sendNewList(const Server &server, const Row &row)
{
    const QString key = server.key;
    postList(server, QStringLiteral("getPlaylists"), { },
        [this, key, server, row](Answer answer, const QJsonObject &top) {
            const QJsonValue lists = top.value(QStringLiteral("playlists"));
            if (answer != Answer::Ok || !lists.isObject())
                return listAnswered(key, row, top);
            QHash<QString, int> counts;
            const QJsonArray all = lists.toObject().value(QStringLiteral("playlist")).toArray();
            const QStringList named = namedLists(all, row.listName.toString());
            for (const QJsonValue &each : all) {
                const QJsonObject list = each.toObject();
                counts.insert(list.value(QStringLiteral("id")).toVariant().toString(),
                    list.value(QStringLiteral("songCount")).toInt(-1));
            }
            if (const std::optional<QStringList> before = songsOf(row.listChanged)) {
                for (const QString &id : std::as_const(named)) {
                    if (before->contains(id))
                        continue;
                    // (round 3) it may have come out short, its answer lost with it
                    const qsizetype asked
                        = songsOf(row.listSongs).value_or(QStringList()).size() - row.gone.size();
                    const int count = counts.value(id, -1);
                    return listTaken(
                        key, row, QString(), count >= 0 && count < asked ? asked - count : 0);
                }
                // (N8A-LOCKS) not there yet: a gateway may give up before Navidrome has made it
                State &state = states[key];
                if (triesOf(key, row) < kListTries && !state.lookedFor.contains(row.seq)) {
                    state.lookedFor.insert(row.seq);
                    return listWaits(key);
                }
                state.lookedFor.remove(row.seq);
                Row again = row;
                again.sentAgain = true;
                return writeList(server, again, 0);
            } else {
                const Db handle(dbPath(key), false);
                if (!handle.ok()
                    || !runWith(handle,
                        QStringLiteral(
                            "UPDATE pending SET listChanged = ? WHERE seq = ? AND timeMs = ?"),
                        { songsText(named), row.seq, row.timeMs }))
                    return listWaits(key); // not sent before it can be told from a second one
                Row sent = row;
                sent.listChanged = songsText(named);
                return writeList(server, sent, 0);
            }
            writeList(server, row, 0);
        });
}

// held: how many songs the server's list shows now.
void Plays::Private::writeList(const Server &server, const Row &row, qsizetype held)
{
    const QString key = server.key;
    if (triesOf(key, row) >= kListTries) // never a fourth write
        return refuseList(key, row, false);
    QString endpoint = QStringLiteral("createPlaylist");
    QList<std::pair<QString, QString>> params;
    if (row.kind == ListDelete) {
        endpoint = QStringLiteral("deletePlaylist");
        params.append({ QStringLiteral("id"), row.listId.toString() });
    } else {
        // readable: it was chosen
        const QStringList songs = songsOf(row.listSongs).value_or(QStringList());
        if (row.kind == ListReplace) {
            // Navidrome changes no song when createPlaylist names none
            if (songs.isEmpty())
                return updateList(server, row, held);
            params.append({ QStringLiteral("playlistId"), row.listId.toString() });
        }
        params.append({ QStringLiteral("name"), row.listName.toString() });
        for (const QString &id : songs) {
            if (row.kind != ListNew || !row.gone.contains(id))
                params.append({ QStringLiteral("songId"), id });
        }
    }
    postList(
        server, endpoint, params, [this, key, server, row](Answer answer, const QJsonObject &top) {
            if (answer != Answer::Ok) {
                if (row.kind != ListNew && isGone(top)) // gone between the check and the write
                    return listNotTaken(key, row, NotTaken::Gone);
                return writeAnswered(server, row, top, false);
            }
            const QJsonObject list = top.value(QStringLiteral("playlist")).toObject();
            const QString changed = list.value(QStringLiteral("changed")).toString();
            const QJsonValue name = list.value(QStringLiteral("name"));
            // (round 3) the answer holds the list: Navidrome drops a song it no longer has, and
            // answers ok
            const QStringList shown = entriesOf(list);
            // (N8A-LOCKS) no songs and a count above 0 came out short too
            const int count = list.value(QStringLiteral("songCount")).toInt(-1);
            const bool told = !shown.isEmpty() || count >= 0;
            const qsizetype asked
                = songsOf(row.listSongs).value_or(QStringList()).size() - row.gone.size();
            Row sent = row; // as the server has it
            qsizetype shortBy = 0;
            QString shortWords;
            if (told && row.kind == ListNew)
                // a copy goes by the count: a song whose file is missing is in the list
                shortBy = std::max<qsizetype>(0, asked - (count >= 0 ? count : shown.size()));
            if (told && row.kind == ListReplace && !changed.isEmpty() && shown.size() < asked
                && !keepShort(key, &sent, changed, name.toString(row.listName.toString()), shown,
                    &shortWords))
                return;
            if (row.kind == ListNew && row.sentAgain)
                return lookForCopies(server, row, shortBy);
            if (row.kind == ListReplace && name.isString() && !changed.isEmpty()
                && name.toString() != row.listName.toString()) {
                // Navidrome reads no name with a playlistId: the rename is a request of its own.
                // The row goes on from this `changed`, so that it can be sent whole again.
                if (!shortWords.isEmpty())
                    emit owner->listNotSent(key, shortWords);
                return renameNext(server, sent, changed, name.toString());
            }
            listTaken(key, sent, changed, shortBy, shortWords);
        });
    // the words for a short list differ when its songs were sent (cameShort)
    if (row.kind == ListReplace && states[key].reply)
        states[key].songsSent.insert(row.seq, row.timeMs);
}

// (N8A-LOCKS, round 2) A copy that was sent again and answered ok: an earlier send may have been
// made after the last look for it. It is confirmed first, so it is taken whatever this look
// gives; more than one new list of its name is said.
void Plays::Private::lookForCopies(const Server &server, const Row &row, qsizetype shortBy)
{
    const QString key = server.key;
    states[key].confirmed.insert(row.seq, row.timeMs);
    takeOut(key);
    if (isRefused(key, server)) // RM-AUTH
        return listTaken(key, row, QString(), shortBy);
    QNetworkReply *reply = post(
        server, QStringLiteral("getPlaylists"), { },
        [this, key, server, row, shortBy](
            QNetworkReply *which, Answer answer, const QJsonObject &top) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            states[key].reply.clear();
            if (answer == Answer::Refused) {
                states[key].refused = server;
            } else if (answer == Answer::Ok) {
                const QString name = row.listName.toString();
                const QStringList before = songsOf(row.listChanged).value_or(QStringList());
                const QStringList named = namedLists(top.value(QStringLiteral("playlists"))
                                                         .toObject()
                                                         .value(QStringLiteral("playlist"))
                                                         .toArray(),
                    name);
                const auto made = std::count_if(named.cbegin(), named.cend(),
                    [&before](const QString &id) { return !before.contains(id); });
                if (made > 1)
                    emit owner->listNotSent(key,
                        Plays::tr("\"%1\" was made %2 times on Navidrome: the first answer came "
                                  "too late. Delete the ones you do not want.")
                            .arg(name, QString::number(made)));
            }
            listTaken(key, row, QString(), shortBy);
        },
        kListAnswerCap);
    states[key].reply = reply;
    if (!reply)
        listTaken(key, row, QString(), shortBy);
}

// The server has the row's songs, under `name` and with this `changed`: the rename is what is left.
void Plays::Private::renameNext(
    const Server &server, const Row &row, const QString &changed, const QString &name)
{
    Row next = row;
    State &state = states[server.key];
    state.note(row.listId.toString(), row.listChanged.toString(), changed, baseOfAnswer(name, row));
    state.wrote(row, changed);
    next.listChanged = changed;
    next.baseName = name;
    next.baseSongs = next.baseSongsNow = songsOf(row.listSongs).value_or(QStringList());
    takeOut(server.key);
    updateList(server, next, 0);
}

// The name, and the first `held` songs taken out, by updatePlaylist. Its answer has no list in it:
// getPlaylist gives the `changed`, believed only when the list is the one asked for (one that
// someone else changed since is not taken for ours).
void Plays::Private::updateList(const Server &server, const Row &row, qsizetype held)
{
    const QString key = server.key;
    const QString listId = row.listId.toString();
    QList<std::pair<QString, QString>> params { { QStringLiteral("playlistId"), listId },
        { QStringLiteral("name"), row.listName.toString() } };
    for (qsizetype at = 0; at < held; ++at)
        params.append({ QStringLiteral("songIndexToRemove"), QString::number(at) });
    // (round 3) the songs are on the server already: only the name can still be refused
    const bool songsThere = row.baseName && *row.baseName != row.listName.toString()
        && row.baseSongs == songsOf(row.listSongs).value_or(QStringList());
    if (triesOf(key, row) >= kListTries) // never a fourth write
        return refuseList(key, row, songsThere);
    postList(server, QStringLiteral("updatePlaylist"), params,
        [this, key, server, row, listId, songsThere](Answer answer, const QJsonObject &top) {
            if (answer != Answer::Ok) {
                if (isGone(top))
                    return listNotTaken(key, row, NotTaken::Gone);
                return writeAnswered(server, row, top, songsThere);
            }
            postList(server, QStringLiteral("getPlaylist"), { { QStringLiteral("id"), listId } },
                [this, key, row](Answer read, const QJsonObject &now) {
                    const QJsonObject list = now.value(QStringLiteral("playlist")).toObject();
                    const bool ours = read == Answer::Ok && isAsAsked(list, row);
                    listTaken(key, row,
                        ours ? list.value(QStringLiteral("changed")).toString() : QString());
                });
        });
}

// The server took it: confirmed, as a play is, so never sent again though its row stays.
void Plays::Private::listTaken(const QString &key, const Row &row, const QString &changed,
    qsizetype shortBy, const QString &shortWords)
{
    State &state = states[key];
    state.sending = false;
    state.listSeq = 0;
    state.listTries.remove(row.seq);
    state.confirmed.insert(row.seq, row.timeMs);
    if (row.kind == ListReplace && !changed.isEmpty())
        state.note(row.listId.toString(), row.listChanged.toString(), changed,
            baseOfAnswer(row.listName.toString(), row));
    if (row.kind != ListNew)
        state.wrote(row, changed);
    takeOut(key);
    if (!shortWords.isEmpty())
        emit owner->listNotSent(key, shortWords);
    // a copy: all that are missing, those not sent and those the server dropped
    const qsizetype missing = row.gone.size() + shortBy;
    if (row.kind == ListNew && missing > 0) {
        const QString name = row.listName.toString();
        emit owner->listNotSent(key,
            missing == 1
                ? Plays::tr("\"%1\" was made on Navidrome without 1 song that is no longer there.")
                      .arg(name)
                : Plays::tr("\"%1\" was made on Navidrome without %2 songs that are no longer "
                            "there.")
                      .arg(name)
                      .arg(missing));
    }
    sendNext(key);
}

namespace {

// Whether an edit or a delete of this list, other than the row `seq`, still waits.
bool newerWaits(const Db &handle, const QString &listId, qint64 seq, const Confirmed &confirmed)
{
    const QList<Row> rows = readRows(handle);
    return std::any_of(rows.cbegin(), rows.cend(), [&](const Row &row) {
        return (row.kind == ListReplace || row.kind == ListDelete) && row.seq != seq
            && row.listId.toString() == listId && !isConfirmed(confirmed, row);
    });
}

// RM-LISTS (round 3): the catalogue's list is made the server's, as getPlaylist gave it: put back
// when a delete had taken it out. A file that no sync has filled has no list to show.
bool showServerList(const Db &handle, const QJsonObject &list, bool partial)
{
    const QSqlDatabase db = handle.db();
    if (!db.tables().contains(QStringLiteral("playlists")))
        return true;
    if (!db.record(QStringLiteral("playlists")).contains(QStringLiteral("partial"))
        && !runWith(
            handle, QStringLiteral("ALTER TABLE playlists ADD COLUMN partial INTEGER"), { }))
        return false;
    const QString id = list.value(QStringLiteral("id")).toString();
    const QString name = list.value(QStringLiteral("name")).toString();
    return hideList(db, id)
        && runWith(handle,
            QStringLiteral("INSERT INTO playlists (id, name, owner, changed, readonly, partial) "
                           "VALUES (?, ?, ?, ?, ?, ?)"),
            { id, name, list.value(QStringLiteral("owner")).toString(),
                list.value(QStringLiteral("changed")).toString(),
                list.value(QStringLiteral("readonly")).toBool() ? 1 : 0, partial ? 1 : 0 })
        && showList(db, id, name, entriesOf(list));
}

// The catalogue's list after a write of ours: these songs, this name, this `changed`.
bool showAsWritten(const Db &handle, const QString &listId, const QString &name,
    const QStringList &songIds, const QString &changed)
{
    if (!handle.db().tables().contains(QStringLiteral("playlists")))
        return true; // (N8A-LOCKS) no list to show
    return showList(handle.db(), listId, name, songIds)
        && runWith(handle, QStringLiteral("UPDATE playlists SET changed = ? WHERE id = ?"),
            { changed, listId });
}

bool keepVersion(const Db &handle, const Row &row, const QString &keptName)
{
    return runWith(handle,
               QStringLiteral("CREATE TABLE IF NOT EXISTS kept_lists (seq INTEGER PRIMARY KEY "
                              "AUTOINCREMENT, playlistId TEXT, name TEXT, songs TEXT)"),
               { })
        && runWith(handle,
            QStringLiteral("INSERT INTO kept_lists (playlistId, name, songs) VALUES (?, ?, ?)"),
            { row.listId, keptName, row.listSongs });
}

}

// RM-LISTS (round 3): the write came out short (`shown` is what the server's list now holds). The
// whole version is kept, the waiting row is shortened to what is there (so that a rename tried
// again keeps nothing twice) and the catalogue shows it, in one transaction. False when the file
// does not take that: nothing is said, and the row is sent again after the wait.
bool Plays::Private::keepShort(const QString &key, Row *row, const QString &changed,
    const QString &serverName, const QStringList &shown, QString *words)
{
    const QString listId = row->listId.toString();
    const QString name = row->listName.toString();
    const QString keptName = Plays::keptListName(name);
    const qsizetype missing = songsOf(row->listSongs).value_or(QStringList()).size() - shown.size();
    QHash<QString, Row> keys;
    const QList<Row> began = songRowsOf(row->songRows).value_or(QList<Row>());
    for (const Row &song : began)
        keys.insert(song.songId, song);
    QList<Row> there;
    for (const QString &id : shown) {
        Row song = keys.value(id);
        song.songId = id;
        there.append(song);
    }
    Row next = *row;
    next.listSongs = songsText(shown);
    next.songRows = songRowsText(there);
    const QString base = baseOfAnswer(serverName, next);
    State &state = states[key];
    // remembered whatever the file does: the server's list is ours
    state.note(listId, row->listChanged.toString(), changed, base);
    state.wrote(next, changed);
    bool wrote = false;
    {
        const Db handle(dbPath(key), false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            wrote = keepVersion(handle, *row, keptName)
                && runWith(handle,
                    QStringLiteral(
                        "UPDATE pending SET listSongs = ?, listChanged = ?, listBase = ? "
                        "WHERE seq = ? AND timeMs = ?"),
                    { next.songRows, changed, base, row->seq, row->timeMs })
                && (newerWaits(handle, listId, row->seq, state.confirmed)
                    || showAsWritten(handle, listId, name, shown, changed))
                && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (!wrote) {
        listWaits(key);
        return false;
    }
    *words = missing == 1
        ? Plays::tr(
              "Navidrome shows \"%1\" without 1 of its songs: your version is kept as \"%2\".")
              .arg(name, keptName)
        : Plays::tr(
              "Navidrome shows \"%1\" without %3 of its songs: your version is kept as \"%2\".")
              .arg(name, keptName, QString::number(missing));
    *row = next;
    return true;
}

// RM-LISTS (round 3): the songs are on the server and it will not take the new name. Nothing is
// left to keep; the catalogue has the old name again.
void Plays::Private::nameNotTaken(const QString &key, const Row &row)
{
    State &state = states[key];
    state.sending = false;
    state.listSeq = 0;
    const QString listId = row.listId.toString();
    const QString oldName = *row.baseName;
    bool wrote = false;
    {
        const Db handle(dbPath(key), false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            wrote = runWith(handle,
                        QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
                        { row.seq, row.timeMs })
                && (newerWaits(handle, listId, row.seq, state.confirmed)
                    || showAsWritten(handle, listId, oldName,
                        songsOf(row.listSongs).value_or(QStringList()), row.listChanged.toString()))
                && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (!wrote) // nothing said, nothing dropped: looked at again after the wait
        return waitThenSend(key);
    state.listTries.remove(row.seq);
    // a sync that read the list before these writes is given the old name too
    if (const auto written = state.written.find(listId); written != state.written.end())
        written->name = oldName;
    emit owner->listNotSent(key,
        Plays::tr("The songs of \"%1\" are on Navidrome, but it did not take the new name \"%2\".")
            .arg(oldName, row.listName.toString()));
    sendNext(key);
}

// RM-LISTS: the server does not get it (its list changed meanwhile, or is gone; it refused; a song
// is no longer there): what it has stays. A version is kept beside the catalogue and its row
// dropped in one transaction, and only then said.
void Plays::Private::listNotTaken(
    const QString &key, const Row &row, NotTaken why, const QJsonObject &theirs)
{
    State &state = states[key];
    state.sending = false;
    state.listSeq = 0;
    const QString name = row.listName.toString();
    const QString keptName = Plays::keptListName(name);
    const QString listId = row.listId.toString();
    bool wrote = false;
    bool shown = false; // (round 3) the catalogue now shows the server's list
    const bool deleted = row.kind == ListDelete && why == NotTaken::Gone;
    {
        const Db handle(dbPath(key), false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            wrote = (row.kind == ListDelete || keepVersion(handle, row, keptName))
                && runWith(handle,
                    QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
                    { row.seq, row.timeMs });
            if (wrote && !theirs.isEmpty()
                && !newerWaits(handle, listId, row.seq, state.confirmed)) {
                shown = true;
                const bool partial = why == NotTaken::Hidden
                    || theirs.value(QStringLiteral("songCount")).toInt() > entriesOf(theirs).size();
                wrote = showServerList(handle, theirs, partial);
            }
            // (N8A-LOCKS) a delete that finds the list gone is done, whoever deleted it
            if (wrote && deleted && handle.db().tables().contains(QStringLiteral("playlists")))
                wrote = hideList(handle.db(), listId);
            wrote = wrote && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (!wrote) // nothing said, nothing dropped: looked at again after the wait
        return waitThenSend(key);
    state.listTries.remove(row.seq);
    // (N8A-LOCKS) remembered as our own writes are: a sync that read the list before stores
    // nothing older over it
    if (deleted) {
        state.wrote(row, QString());
    } else if (shown) {
        const QString changed = theirs.value(QStringLiteral("changed")).toString();
        if (changed.isEmpty()) {
            state.written.remove(listId);
        } else {
            Row as = row;
            as.kind = ListReplace;
            as.listName = theirs.value(QStringLiteral("name")).toString();
            as.listSongs = songsText(entriesOf(theirs));
            state.wrote(as, changed);
        }
    }
    if (why == NotTaken::CameShort) { // the list as the server names it, the version as he did
        const qsizetype missing
            = songsOf(row.listSongs).value_or(QStringList()).size() - entriesOf(theirs).size();
        const QString theirName = theirs.value(QStringLiteral("name")).toString();
        emit owner->listNotSent(key,
            missing == 1 ? Plays::tr("Navidrome shows \"%1\" without 1 of its songs: your version "
                                     "is kept as \"%2\".")
                               .arg(theirName, keptName)
                         : Plays::tr("Navidrome shows \"%1\" without %3 of its songs: your version "
                                     "is kept as \"%2\".")
                               .arg(theirName, keptName, QString::number(missing)));
    } else if (row.kind != ListDelete) {
        const QString words = why == NotTaken::Refused
            ? Plays::tr("Navidrome did not take \"%1\": your version is kept as \"%2\".")
            : why == NotTaken::SongsGone
            ? Plays::tr("\"%1\" has songs that are no longer on Navidrome: your version is kept "
                        "as \"%2\".")
            : why == NotTaken::Hidden
            ? Plays::tr("\"%1\" has songs whose files Navidrome cannot find just now: your version "
                        "is kept as \"%2\".")
            : Plays::tr("\"%1\" changed on Navidrome meanwhile: your version is kept as \"%2\".");
        emit owner->listNotSent(key, words.arg(name, keptName));
    } else if (why == NotTaken::Refused) {
        emit owner->listNotSent(key, Plays::tr("Navidrome did not delete \"%1\".").arg(name));
    } else if (why != NotTaken::Gone) {
        emit owner->listNotSent(
            key, Plays::tr("\"%1\" changed on Navidrome meanwhile: it was not deleted.").arg(name));
    }
    sendNext(key);
}

// RM-LISTS: the catalogue shows the edit and the queue takes it, or neither. A waiting edit of the
// same list, not the one on its way, is replaced.
bool Plays::Private::editList(const QString &key, const QString &listId, Kind kind,
    const QString &name, const QStringList &songIds, QString *error)
{
    auto fail = [error](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    const QString notHeld = Plays::tr("The playlist is not in Navidrome's catalogue.");
    const QString notSaved = Plays::tr("The playlist change could not be saved.");
    if (kind == ListReplace && name.trimmed().isEmpty())
        return fail(Plays::tr("A playlist needs a name."));
    if (!safeKey(key) || !QFileInfo::exists(dbPath(key)))
        return fail(notHeld);
    State &state = states[key];
    qint64 flightSeq = 0;
    {
        const Db handle(dbPath(key), true);
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return fail(notSaved);
        auto undo = [&](const QString &words) {
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            return fail(words);
        };
        QSqlQuery list(handle.db());
        if (!list.prepare(
                QStringLiteral("SELECT name, changed, readonly FROM playlists WHERE id = ?")))
            return undo(notSaved);
        list.addBindValue(listId);
        if (!list.exec())
            return undo(notSaved);
        if (!list.next())
            return undo(notHeld);
        const QString heldName = list.value(0).toString();
        const QString heldChanged = list.value(1).toString();
        const bool readonly = list.value(2).toInt() != 0;
        list.finish();
        if (readonly)
            return undo(Plays::tr("This playlist is read-only on Navidrome."));
        // RM-LISTS (round 3): the last sync saw that songs of it were hidden: the owner has not
        // seen them, and the whole new list would take them out. A delete is what he asked for.
        QSqlQuery partial(handle.db());
        if (partial.prepare(QStringLiteral("SELECT partial FROM playlists WHERE id = ?"))) {
            partial.addBindValue(listId);
            if (!partial.exec() || !partial.next())
                return undo(notSaved);
            if (kind == ListReplace && partial.value(0).toInt() != 0)
                return undo(Plays::tr(
                    "Some songs of \"%1\" cannot be found on Navidrome just now, so it "
                    "cannot be changed. Sync again when their files are back, or have been "
                    "removed for good under Missing Files in Navidrome's settings.")
                        .arg(heldName));
        } // no such column: no sync has written this file since
        partial.finish();
        QList<Row> songs;
        bool held = true;
        if (!readSongRows(handle.db(), songIds, &songs, &held))
            return undo(notSaved);
        if (!held)
            return undo(Plays::tr("A song is not in Navidrome's catalogue."));
        if (!insertHeld(handle, state, &flightSeq))
            return undo(notSaved);
        // the `changed` the oldest waiting edit of this list began from, else the catalogue's
        QString began = heldChanged;
        // (round 3) and the list it began from: what the catalogue showed the owner
        QStringList shownIds;
        QSqlQuery shown(handle.db());
        if (!shown.prepare(QStringLiteral(
                "SELECT songId FROM playlist_songs WHERE playlistId = ? ORDER BY position")))
            return undo(notSaved);
        shown.addBindValue(listId);
        if (!shown.exec())
            return undo(notSaved);
        while (shown.next())
            shownIds.append(shown.value(0).toString());
        shown.finish();
        QList<Row> shownSongs;
        if (!readSongRows(handle.db(), shownIds, &shownSongs) || !queueHasBase(handle.db()))
            return undo(notSaved);
        QVariant base = baseText(heldName, shownSongs);
        const QList<Row> rows = readRows(handle);
        for (const Row &row : rows) {
            if ((row.kind == ListReplace || row.kind == ListDelete)
                && row.listId.toString() == listId && !isConfirmed(state.confirmed, row)) {
                began = row.listChanged.toString();
                base = state.baseFrom(row);
                break;
            }
        }
        began = state.from(listId, began);
        const QString shownName = kind == ListDelete ? heldName : name;
        const bool wrote
            = runWith(handle,
                  QStringLiteral("DELETE FROM pending WHERE listId = ? AND kind IN (?, ?) AND "
                                 "seq <> ?"),
                  { listId, int(ListReplace), int(ListDelete), state.listSeq })
            && (kind == ListDelete ? hideList(handle.db(), listId)
                                   : showList(handle.db(), listId, name, songIds))
            && runWith(handle,
                QStringLiteral("INSERT INTO pending (songId, timeMs, kind, ") + kListColumns
                    + QStringLiteral(", listBase) VALUES ('', ?, ?, ?, ?, ?, ?, ?)"),
                { nowMs(), int(kind), listId, shownName, songRowsText(songs), began, base })
            && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
        if (!wrote)
            return undo(notSaved);
    }
    if (flightSeq != 0)
        state.flightSeq = flightSeq;
    state.memory.clear();
    rememberAddress(key);
    sayWritten(key);
    sendNext(key);
    return true;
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

// RM-LISTS (round 2): where the catalogue shows a list with a `changed` it had before linuxBee's
// write, a sync that read it earlier stored it: it is given what was written. A waiting edit of the
// list is already shown over it, so only `changed` is given then. Any other `changed` stays.
void Plays::Private::showWritten(const QString &key)
{
    State &state = states[key];
    if (state.written.isEmpty() || !safeKey(key))
        return;
    const Db handle(dbPath(key), false);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    QSet<QString> waits;
    const QList<Row> rows = readRows(handle);
    for (const Row &row : rows) {
        if ((row.kind == ListReplace || row.kind == ListDelete)
            && !isConfirmed(state.confirmed, row))
            waits.insert(row.listId.toString());
    }
    bool wrote = true;
    for (auto it = state.written.constBegin(); wrote && it != state.written.constEnd(); ++it) {
        QSqlQuery held(handle.db());
        wrote = held.prepare(QStringLiteral("SELECT changed FROM playlists WHERE id = ?"));
        if (!wrote)
            break;
        held.addBindValue(it.key());
        wrote = held.exec();
        if (!wrote || !held.next() || !it->before.contains(held.value(0).toString()))
            continue;
        held.finish();
        if (!waits.contains(it.key()))
            wrote = it->deleted ? hideList(handle.db(), it.key())
                                : showList(handle.db(), it.key(), it->name, it->songs);
        if (wrote && !it->deleted && !it->changed.isEmpty())
            wrote = runWith(handle, QStringLiteral("UPDATE playlists SET changed = ? WHERE id = ?"),
                { it->changed, it.key() });
    }
    if (!wrote || !QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT")))
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
    else // (round 3) the next sync begins after these writes: what it reads is the server's word
        state.written.clear();
}

void Plays::catalogueSynced(const QString &serverKey)
{
    d->states[serverKey].synced = true;
    d->showWritten(serverKey);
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
