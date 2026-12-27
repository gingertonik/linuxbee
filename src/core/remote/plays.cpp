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
#include <QRandomGenerator>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSysInfo>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>

#include <sys/stat.h>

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
// RM-REFUSED: a play, a rating or a Love is kept at the server's refusal of this number.
constexpr int kRefusalsKept = 3;
// RM-LOOK: after this many waits in a row that ended in a failed look, a play held in memory is
// sent by its own id.
constexpr int kWaitsBeforeById = 5;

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

bool isChange(int kind)
{
    return kind == Rating || kind == Love;
}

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
    // how often its answer was no ok, as the file has it (for a play or a change: refused)
    int tries = 0;
    bool refused = false; // RM-REFUSED: kept, not sent again in this run
    QJsonObject seen; // of a list row on its way: the server's list, as the last look gave it
    bool sentAgain = false; // of a copy on its way: an earlier send of it may have been taken
};

// RM-LOOK: a look that fails is not an answer of "nothing there". Every look below gives nothing
// (an empty optional, or Found::Failed) when it could not be made, and the caller stops at that.

// Whether this file has a table (or view) of this name: an older file lacks some.
std::optional<bool> tableThere(const QSqlDatabase &db, const QString &name)
{
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("SELECT 1 FROM sqlite_master WHERE type IN ('table', 'view') "
                                      "AND name = ? COLLATE NOCASE")))
        return std::nullopt;
    query.addBindValue(name);
    if (!query.exec())
        return std::nullopt;
    const bool there = query.next();
    if (query.lastError().isValid())
        return std::nullopt;
    return there;
}

// The names of the columns of a table; none when the file has no such table.
std::optional<QStringList> columnsOf(const QSqlDatabase &db, const QString &table)
{
    QStringList names;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table)))
        return std::nullopt;
    while (query.next())
        names.append(query.value(1).toString());
    if (query.lastError().isValid())
        return std::nullopt;
    return names;
}

std::optional<bool> columnThere(const QSqlDatabase &db, const QString &table, const QString &column)
{
    const std::optional<QStringList> names = columnsOf(db, table);
    if (!names)
        return std::nullopt;
    return names->contains(column, Qt::CaseInsensitive);
}

std::optional<QStringList> queueColumns(const QSqlDatabase &db)
{
    return columnsOf(db, QStringLiteral("pending"));
}

// Whether a queue with these columns has those of a change: a queue made before RM-RATE has not.
// No columns at all is no queue, and nothing in it is read as a play.
bool queueHasKinds(const QStringList &names)
{
    return names.isEmpty()
        || (names.contains(QLatin1String("kind")) && names.contains(QLatin1String("value")));
}

// The same for the columns of a list row (RM-LISTS): a queue made before has none, and no list row.
bool queueHasLists(const QStringList &names)
{
    return names.isEmpty()
        || (names.contains(QLatin1String("listId")) && names.contains(QLatin1String("listName"))
            && names.contains(QLatin1String("listSongs"))
            && names.contains(QLatin1String("listChanged")));
}

// The same for the list an edit began from (RM-LISTS, round 3).
bool queueHasBase(const QStringList &names)
{
    return names.contains(QLatin1String("listBase"));
}

// A queue made before gains the columns it lacks. A file that is held or read-only refuses; its
// rows are still read and sent, and the next open tries again.
void addQueueColumns(const QSqlDatabase &db)
{
    const std::optional<QStringList> names = queueColumns(db);
    if (!names || names->isEmpty()) // no queue, or not told: the next open tries again
        return;
    const std::pair<const char *, const char *> wanted[]
        = { { "kind", "INTEGER NOT NULL DEFAULT 0" }, { "value", "INTEGER NOT NULL DEFAULT 0" },
              { "listId", "TEXT" }, { "listName", "TEXT" }, { "listSongs", "TEXT" },
              { "listChanged", "TEXT" }, { "listBase", "TEXT" }, { "tries", "INTEGER" },
              { "refused", "INTEGER" } };
    for (const auto &[name, type] : wanted) {
        if (!names->contains(QLatin1String(name)))
            QSqlQuery(db).exec(QStringLiteral("ALTER TABLE pending ADD COLUMN %1 %2")
                    .arg(QLatin1String(name), QLatin1String(type)));
    }
}

// RM-MBID: the recording id the catalogue has for a song; a null value when it has not the song,
// or when no open has brought its file up yet (the column is then not there). Nothing when the
// look failed.
std::optional<QVariant> recordingOf(const QSqlDatabase &db, const QString &songId)
{
    const std::optional<bool> column
        = columnThere(db, QStringLiteral("songs"), QStringLiteral("mbid"));
    if (!column)
        return std::nullopt;
    if (!*column)
        return QVariant();
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("SELECT mbid FROM songs WHERE id = ?")))
        return std::nullopt;
    query.addBindValue(songId);
    if (!query.exec())
        return std::nullopt;
    const QVariant mbid = query.next() ? query.value(0) : QVariant();
    if (query.lastError().isValid())
        return std::nullopt;
    return mbid;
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
    const std::optional<QStringList> names = queueColumns(db);
    if (!names
        || (!names->contains(QLatin1String("mbid"))
            && !QSqlQuery(db).exec(QStringLiteral("ALTER TABLE pending ADD COLUMN mbid TEXT"))))
        return false;
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("UPDATE pending SET mbid = ? WHERE seq = ?")))
        return false;
    query.addBindValue(mbid);
    query.addBindValue(seq);
    return query.exec() && query.numRowsAffected() == 1;
}

// RM-LOOK: "is the file there" is a look too. It is not there only when the system says so; a
// folder that may not be entered, say, is a look that failed.
enum class Presence { There, NotThere, Unknown };

Presence presenceOf(const QString &path)
{
    struct stat info { };
    if (::stat(QFile::encodeName(path).constData(), &info) == 0)
        return Presence::There;
    return errno == ENOENT || errno == ENOTDIR ? Presence::NotThere : Presence::Unknown;
}

// Makes the folder and an empty file for a queue, where there is none. RM-LOOK: a file that is
// there is never emptied, and it is the owner's alone from the start, through a link too.
void makeQueueFile(const QString &path)
{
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
    if (made.open(QIODevice::ReadWrite, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        made.close();
}

// A connection to one server's remote.db for the length of one call.
class Db {
public:
    // presence: what the caller's look at the path said; only a file that is there is opened.
    // create: the tables of a queue are made (an enqueue). busyMs: how long a statement waits for
    // another writer; 0 is not at all.
    Db(const QString &path, Presence presence, bool create, int busyMs)
        : m_name(QStringLiteral("linuxbee-remote-plays-%1").arg(nextConnection.fetch_add(1)))
    {
        if (presence != Presence::There)
            return;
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
                "tries INTEGER, mbid TEXT, refused INTEGER)"));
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

// The SELECT for a queue with these columns. They are asked for once for the whole statement.
QString selectRows(const QStringList &names)
{
    const auto column = [&names](const char *name) {
        return names.contains(QLatin1String(name)) ? QStringLiteral(", ") + QLatin1String(name)
                                                   : QStringLiteral(", NULL");
    };
    return QStringLiteral("SELECT seq, songId, timeMs, kept, ") + kIdColumns
        + (queueHasKinds(names) ? QStringLiteral(", kind, value") : QStringLiteral(", 0, 0"))
        + QStringLiteral(", ")
        + (queueHasLists(names) ? kListColumns : QStringLiteral("NULL, NULL, NULL, NULL"))
        + column("listBase") + column("tries") + column("mbid") + column("refused")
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
    row.refused = query.value(19).toInt() != 0;
    return row;
}

// An impossible time keeps a play apart. A change's time is never sent, so it is not asked.
bool badTime(const Row &row, qint64 nowMs)
{
    return row.kind == Play && impossibleTime(row.timeMs, nowMs);
}

// At most `limit` rows after `after`, oldest first; every row when `limit` is negative. None when
// the file has no queue yet; nothing when it could not be read whole.
std::optional<QList<Row>> readRowsAfter(const Db &handle, qint64 after, int limit)
{
    if (!handle.ok())
        return std::nullopt;
    const std::optional<QStringList> names = queueColumns(handle.db());
    if (!names)
        return std::nullopt;
    if (names->isEmpty())
        return QList<Row>(); // no table yet: nothing is waiting
    QSqlQuery query(handle.db());
    if (!query.prepare(selectRows(*names) + QStringLiteral(" WHERE seq > ? ORDER BY seq LIMIT ?")))
        return std::nullopt;
    query.addBindValue(after);
    query.addBindValue(limit);
    if (!query.exec())
        return std::nullopt;
    QList<Row> rows;
    while (query.next())
        rows.append(rowFrom(query));
    if (query.lastError().isValid())
        return std::nullopt;
    return rows;
}

std::optional<QList<Row>> readRows(const Db &handle)
{
    return readRowsAfter(handle, std::numeric_limits<qint64>::min(), -1);
}

// RM-PLAYS (round 4): the rows the server has confirmed that are still in the file, each known by
// its number and its time together: a seq can be given again (rows carried in are numbered
// downward, another file in that place numbers from 1), and a row with another time is another
// play, neither passed over nor taken out. One is forgotten only when its row was taken out.
using RowId = std::pair<qint64, qint64>; // seq, timeMs
using Confirmed = QSet<RowId>;

bool isConfirmed(const Confirmed &confirmed, const Row &row)
{
    return confirmed.contains({ row.seq, row.timeMs });
}

// RM-REFUSED: the count and the mark of the row `seq`, inside the transaction that wrote the row.
// A row never refused writes nothing. False when the file refused.
bool keepRefusal(const QSqlDatabase &db, qint64 seq, int tries, bool refused)
{
    if (tries == 0 && !refused)
        return true;
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("UPDATE pending SET tries = ?, refused = ? WHERE seq = ?")))
        return false;
    query.addBindValue(tries);
    query.addBindValue(refused ? 1 : 0);
    query.addBindValue(seq);
    return query.exec() && query.numRowsAffected() == 1;
}

// How many rows after `after` are kept because their song is gone (an impossible time and a
// confirmed row are apart). Nothing when the file could not be read.
std::optional<int> keptAfter(const Db &handle, qint64 after, qint64 nowMs,
    const Confirmed &confirmed, const QSet<RowId> &apart)
{
    const std::optional<QStringList> names = queueColumns(handle.db());
    if (!names)
        return std::nullopt;
    QSqlQuery query(handle.db());
    const QString possible = queueHasKinds(*names)
        ? QStringLiteral("(kind <> 0 OR (timeMs > 0 AND timeMs <= ?))")
        : QStringLiteral("(timeMs > 0 AND timeMs <= ?)");
    const QString taken = names->contains(QLatin1String("refused"))
        ? QStringLiteral(" AND (refused IS NULL OR refused = 0)")
        : QString();
    if (!query.prepare(
            QStringLiteral("SELECT seq, timeMs FROM pending WHERE seq > ? AND kept = 1 AND ")
            + possible + taken))
        return std::nullopt;
    query.addBindValue(after);
    query.addBindValue(nowMs + kDayMs);
    if (!query.exec())
        return std::nullopt;
    int kept = 0;
    while (query.next()) {
        Row row;
        row.seq = query.value(0).toLongLong();
        row.timeMs = query.value(1).toLongLong();
        kept += isConfirmed(confirmed, row) || apart.contains({ row.seq, row.timeMs }) ? 0 : 1;
    }
    if (query.lastError().isValid())
        return std::nullopt;
    return kept;
}

std::optional<bool> catalogueHoldsSongs(const Db &handle)
{
    const std::optional<bool> table = tableThere(handle.db(), QStringLiteral("songs"));
    if (!table || !*table)
        return table;
    QSqlQuery query(handle.db());
    if (!query.exec(QStringLiteral("SELECT 1 FROM songs LIMIT 1")))
        return std::nullopt;
    const bool holds = query.next();
    if (query.lastError().isValid())
        return std::nullopt;
    return holds;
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
// Nothing when the look failed, at its start or after any row.
std::optional<int> songsMatching(
    const QSqlDatabase &db, const QString &where, const QList<QVariant> &values, QString *first)
{
    QSqlQuery query(db);
    if (!query.prepare(QStringLiteral("SELECT id FROM songs WHERE ") + where))
        return std::nullopt;
    for (const QVariant &value : values)
        query.addBindValue(value);
    if (!query.exec())
        return std::nullopt;
    int count = 0;
    while (query.next()) {
        if (count++ == 0 && first)
            *first = query.value(0).toString();
    }
    if (query.lastError().isValid())
        return std::nullopt;
    return count;
}

enum class Found { Same, Again, Missing, Failed };

// RM-PLAYS, a vanished id: the id as it is; else by the recording id (RM-MBID), when exactly one
// song has it; else by (album id, disc, track); else by (album, album artist, disc, track, title).
// A match is taken only when exactly one song fits, and never a song known to be another
// recording: a play is never sent for a song that may be another. A look that fails ends the
// search (RM-LOOK).
Found lookFor(const QSqlDatabase &db, Row *row)
{
    const std::optional<int> same
        = songsMatching(db, QStringLiteral("id = ?"), { row->songId }, nullptr);
    if (!same)
        return Found::Failed;
    if (*same > 0)
        return Found::Same;
    QString id;
    bool byRecording = false; // the row and the catalogue can both name a recording
    if (hasText(row->mbid)) {
        const std::optional<bool> column
            = columnThere(db, QStringLiteral("songs"), QStringLiteral("mbid"));
        if (!column)
            return Found::Failed;
        byRecording = *column;
    }
    // RM-MBID: the same recording on an album and on a compilation is two songs with one id, so
    // several decide nothing, and the album's keys are tried.
    if (byRecording) {
        const std::optional<int> fits
            = songsMatching(db, QStringLiteral("mbid = ?"), { row->mbid }, &id);
        if (!fits)
            return Found::Failed;
        if (*fits == 1) {
            row->songId = id;
            return Found::Again;
        }
    }
    // The one song another key fits, unless it is known to be another recording.
    const auto take = [&]() {
        if (byRecording) {
            const std::optional<QVariant> theirs = recordingOf(db, id);
            if (!theirs)
                return Found::Failed;
            if (hasText(*theirs)
                && theirs->toString().compare(row->mbid.toString(), Qt::CaseInsensitive) != 0)
                return Found::Missing;
        }
        row->songId = id;
        return Found::Again;
    };
    // The first key that fits any song decides: one is taken, several keep the play.
    if (hasText(row->albumId)) {
        const std::optional<int> fits
            = songsMatching(db, QStringLiteral("albumId = ? AND disc IS ? AND track IS ?"),
                { row->albumId, row->disc, row->track }, &id);
        if (!fits)
            return Found::Failed;
        if (*fits == 1)
            return take();
        if (*fits > 1)
            return Found::Missing;
    }
    if (hasText(row->album) && hasText(row->title)) {
        const std::optional<int> fits = songsMatching(db,
            QStringLiteral("album IS ? AND albumArtist IS ? AND disc IS ? AND track IS ? AND "
                           "title IS ?"),
            { row->album, row->albumArtist, row->disc, row->track, row->title }, &id);
        if (!fits)
            return Found::Failed;
        if (*fits == 1)
            return take();
    }
    return Found::Missing;
}

// The id the song of a row has now: its own when the catalogue holds no song to look in, or none
// fits. Nothing when the look failed.
std::optional<QString> idNow(const QSqlDatabase &db, Row row, bool holds)
{
    if (holds && lookFor(db, &row) == Found::Failed)
        return std::nullopt;
    return row.songId;
}

// Whether two rows are of one song. Nothing when that could not be looked at.
std::optional<bool> sameSong(const QSqlDatabase &db, const Row &a, const Row &b, bool holds)
{
    if (a.songId == b.songId)
        return true;
    const std::optional<QString> first = idNow(db, a, holds);
    const std::optional<QString> second = idNow(db, b, holds);
    if (!first || !second)
        return std::nullopt;
    return *first == *second;
}

// RM-REFUSED: whether a newer change of this one's song and kind waits behind it.
std::optional<bool> changeBehind(const Db &handle, const Row &row)
{
    const std::optional<bool> holds = catalogueHoldsSongs(handle);
    const std::optional<QList<Row>> rows = readRowsAfter(handle, row.seq, -1);
    if (!holds || !rows)
        return std::nullopt;
    for (const Row &other : *rows) {
        if (other.kind != row.kind)
            continue;
        const std::optional<bool> same = sameSong(handle.db(), row, other, *holds);
        if (!same || *same)
            return same;
    }
    return false;
}

bool removeRow(const Db &handle, const RowId &row)
{
    return runWith(handle, QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
        { row.first, row.second });
}

// The time of the latest rating or Love that waits; 0 when none does. Nothing when the look failed.
std::optional<qint64> lastChange(const QSqlDatabase &db)
{
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("SELECT max(timeMs) FROM pending WHERE kind IN (1, 2)"))
        || !query.next())
        return std::nullopt;
    return query.value(0).toLongLong();
}

// RM-REFUSED: a new change of a song takes a refused older one of its kind out, found under the id
// the song has now. False when that could not be looked for or written.
bool takeRefused(const Db &handle, Kind kind, const QString &songId, QList<RowId> *gone)
{
    const std::optional<QStringList> names = queueColumns(handle.db());
    const std::optional<bool> holds = catalogueHoldsSongs(handle);
    const std::optional<QList<Row>> rows = readRows(handle);
    if (!names || !holds || !rows)
        return false;
    Row newer;
    newer.songId = songId;
    for (const Row &row : *rows) {
        if (row.kind != kind || (!row.refused && row.tries < kRefusalsKept))
            continue;
        const std::optional<bool> same = sameSong(handle.db(), row, newer, *holds);
        if (!same)
            return false;
        if (!*same)
            continue;
        if (!removeRow(handle, { row.seq, row.timeMs }))
            return false;
        gone->append({ row.seq, row.timeMs });
    }
    return true;
}

// RM-REFUSED, a carry: of one song's ratings, and of its Loves, only the latest by its time is
// left. `sent` are changes the server has already: they count, and are not in this file. False when
// a look failed or the file refused.
bool keepLatest(const Db &handle, const QList<Row> &sent)
{
    const std::optional<bool> holds = catalogueHoldsSongs(handle);
    const std::optional<QList<Row>> rows = readRows(handle);
    if (!holds || !rows)
        return false;
    using Song = std::pair<int, QString>; // kind, id
    using When = std::pair<qint64, qint64>; // time, seq
    QHash<Song, When> latest;
    QList<std::pair<Song, Row>> changes;
    const auto note = [&](const Row &row, qint64 seq) {
        const std::optional<QString> id = idNow(handle.db(), row, *holds);
        if (!id)
            return false;
        const Song song { row.kind, *id };
        const When when { row.timeMs, seq };
        const auto found = latest.find(song);
        if (found == latest.end())
            latest.insert(song, when);
        else if (*found < when)
            *found = when;
        return true;
    };
    for (const Row &row : sent) {
        if (!note(row, std::numeric_limits<qint64>::min()))
            return false;
    }
    for (const Row &row : *rows) {
        if (!isChange(row.kind))
            continue;
        const std::optional<QString> id = idNow(handle.db(), row, *holds);
        if (!id || !note(row, row.seq))
            return false;
        changes.append({ { row.kind, *id }, row });
    }
    for (const auto &[song, row] : std::as_const(changes)) {
        if (When { row.timeMs, row.seq } < latest.value(song)
            && !removeRow(handle, { row.seq, row.timeMs }))
            return false;
    }
    return true;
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
        } else if (query.lastError().isValid()) {
            return false;
        } else if (held) {
            *held = false;
        }
        songs->append(song);
    }
    return true;
}

// RM-LISTS: the ids to send for these songs: each as it is while the catalogue has it, else matched
// again as a play is. One that is neither keeps its old id, which is also added to *gone. Nothing
// when a look failed.
std::optional<QStringList> matchedAgain(
    const QSqlDatabase &db, QList<Row> songs, QStringList *gone = nullptr)
{
    QSqlQuery there(db);
    if (!there.prepare(QStringLiteral("SELECT 1 FROM songs WHERE id = ?")))
        return std::nullopt;
    for (Row &song : songs) {
        there.addBindValue(song.songId);
        if (!there.exec())
            return std::nullopt;
        if (there.next())
            continue;
        if (there.lastError().isValid())
            return std::nullopt;
        const Found outcome = lookFor(db, &song);
        if (outcome == Found::Failed)
            return std::nullopt;
        if (outcome == Found::Missing && gone)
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

std::optional<bool> findAgain(
    const QSqlDatabase &db, const QString &songId, const SongKeys &keys, QString *found)
{
    Row row;
    row.songId = songId;
    row.albumId = keys.albumId;
    row.album = keys.album;
    row.albumArtist = keys.albumArtist;
    row.disc = keys.disc;
    row.track = keys.track;
    row.title = keys.title;
    row.mbid = keys.mbid;
    const Found outcome = lookFor(db, &row);
    if (outcome == Found::Failed)
        return std::nullopt;
    if (outcome != Found::Again)
        return false;
    *found = row.songId;
    return true;
}

QString serverAddressKey(const QUrl &address)
{
    return addressKey(address);
}

bool reapplyWaitingChanges(const QSqlDatabase &db, QString *error, QSqlError *met)
{
    const QString unread = QStringLiteral("a waiting change could not be read");
    const std::optional<QStringList> names = queueColumns(db);
    if (!names) {
        *error = unread;
        return false;
    }
    if (names->isEmpty() || !queueHasKinds(*names))
        return true;
    QSqlQuery query(db);
    const QString taken = names->contains(QLatin1String("refused")) // RM-REFUSED: not shown
        ? QStringLiteral(" AND (refused IS NULL OR refused = 0)")
        : QString();
    if (!query.exec(selectRows(*names) + QStringLiteral(" WHERE kind <> 0 AND kept = 0") + taken
            + QStringLiteral(" ORDER BY seq"))) {
        *met = query.lastError();
        *error = met->text();
        return false;
    }
    while (query.next()) {
        Row row = rowFrom(query);
        if (row.kind == ListReplace || row.kind == ListDelete) { // RM-LISTS: never re-matched
            const std::optional<QList<Row>> songs = songRowsOf(row.listSongs);
            bool shown = true;
            if (row.kind == ListDelete) {
                shown = hideList(db, row.listId.toString());
            } else if (songs) {
                const std::optional<QStringList> ids = matchedAgain(db, *songs);
                if (!ids) {
                    *error = unread;
                    return false;
                }
                shown = showList(db, row.listId.toString(), row.listName.toString(), *ids);
            }
            if (!shown) {
                *met = db.lastError();
                *error = db.lastError().isValid() ? db.lastError().text()
                                                  : QStringLiteral("a waiting list edit");
                return false;
            }
            continue;
        }
        if (row.kind != Rating && row.kind != Love) // a new list is not in the catalogue yet
            continue;
        const Found outcome = lookFor(db, &row); // by its old id or the keys of a re-match
        if (outcome == Found::Failed) {
            *error = unread;
            return false;
        }
        if (outcome == Found::Missing)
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
            *met = update.lastError();
            *error = met->text();
            return false;
        }
    }
    if (query.lastError().isValid()) {
        *met = query.lastError();
        *error = met->text();
        return false;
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
        int failedWaits = 0; // waits in a row that ended in a failed look (RM-LOOK)
        // (HELD-PLAYS) ids the server said it has not (70), until a sync has completed
        QSet<QString> notOnServer;
        // (HELD-PLAYS) by memory play: when its question last got no good answer. The one that
        // waited longest is asked next
        QHash<qint64, qint64> badTurn;
        qint64 badTurns = 0;
        qint64 flightSeq = 0; // the row that play was written to while on its way, or 0
        int writtenSeen = 0; // the count notWritten last said
        Confirmed confirmed; // sent and confirmed, their rows not yet taken out (round 4)
        // RM-REFUSED: rows of the file whose count and mark it has not taken yet, as they are to
        // be; and those of them a newer change has since replaced, to be taken out
        QHash<RowId, Row> marks;
        QSet<RowId> superseded;
        QSet<RowId> markedNow; // marked in this run: the first sync does not let them go
        QSet<RowId> refusedInFile; // the marked rows of the file, as last read or written
        int refusedSeen = 0; // the count notTaken last said
        bool unmarked = false; // the marks of earlier runs are gone
        bool latestDue = false; // a carry had no song to look in: looked at after the sync
        bool latestAsked = false; // whether this file was carried into has been looked at
        std::optional<qint64> letGoAt; // when the marks were last let go; none before a sync
        QPointer<QTimer> marking; // the wait before the marks are written again
        // The row as it is to be read; false when it is as good as gone.
        bool asMarked(Row &row) const
        {
            const RowId id { row.seq, row.timeMs };
            if (superseded.contains(id))
                return false;
            if (const auto mark = marks.constFind(id); mark != marks.constEnd()) {
                row.tries = mark->tries;
                row.refused = mark->refused;
            }
            return true;
        }
        QSet<RowId> apart() const // refused or replaced, the file not knowing
        {
            QSet<RowId> rows = superseded;
            for (auto mark = marks.cbegin(); mark != marks.cend(); ++mark) {
                if (mark->refused)
                    rows.insert(mark.key());
            }
            return rows;
        }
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
        // (LISTS-COUNT round 2) seq to time: copies sent once and no more, as far as this run
        // knows. A row from an earlier run is not among them
        QHash<qint64, qint64> sentOnce;
        QHash<QString, int> unreadLooks; // failed looks at one new list of one copy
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
    // RM-LOOK: each queue as waiting() or keptCount() last read it whole in this run
    QHash<QString, QList<Row>> lastRead;
    QList<Row> rowsOf(const QString &key);
    bool closing = false; // the destructor is running: answers to what it aborts are not acted on

    QString dbPath(const QString &key) const
    {
        return remoteData + QLatin1Char('/') + key + QStringLiteral("/remote.db");
    }
    // (HELD-PLAYS) the servers whose file was there at some look of this run
    QSet<QString> wasThere;
    // RM-LOOK: a file that was there in this run and is not now (its drive went away) is a failed
    // look, never "no file".
    Presence presence(const QString &key)
    {
        const Presence found = presenceOf(dbPath(key));
        if (found == Presence::There)
            wasThere.insert(key);
        return found == Presence::NotThere && wasThere.contains(key) ? Presence::Unknown : found;
    }
    // A connection to a server's queue. create: a file is made where there is none (an enqueue).
    // lastTry: the close, the one time a file is made where one was and is gone.
    Db queue(const QString &key, bool create, int busyMs = 0, bool lastTry = false)
    {
        const QString path = dbPath(key);
        Presence found = lastTry ? presenceOf(path) : presence(key);
        if (create && found == Presence::NotThere) {
            makeQueueFile(path);
            found = presence(key);
        }
        return Db(path, found, create, busyMs);
    }
    // The held play to ask the server for next; none when there is none.
    const Mem *nextHeld(const State &state, qint64 now) const
    {
        const Mem *next = nullptr;
        for (const Mem &mem : state.memory) {
            if (impossibleTime(mem.row.timeMs, now) || mem.row.refused
                || state.notOnServer.contains(mem.row.songId))
                continue;
            if (!next || state.badTurn.value(mem.id) < state.badTurn.value(next->id))
                next = &mem;
        }
        return next;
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
    void sendNext(const QString &key, bool force = false, bool waitEnded = false);
    bool sendHeldById(const Server &server);
    void askThenSend(const Server &server, const Row &row, qint64 memId);
    void submit(const Server &server, const Row &chosen, qint64 memId);
    void takeOut(const QString &key, int busyMs = 0);
    Confirmed confirmedOf(const QString &key) const { return states.value(key).confirmed; }
    bool flush(const QString &key, bool lastTry = false);
    bool insertHeld(
        const Db &handle, const State &state, qint64 *flightSeq, QList<RowId> *refused) const;
    void heldWritten(const QString &key, const QList<RowId> &refused);
    bool writeMarks(
        const Db &handle, const State &state, QList<RowId> *refused, QList<RowId> *gone) const;
    void marksWritten(const QString &key, const QList<RowId> &refused, const QList<RowId> &gone);
    bool settle(const QString &key, int busyMs = 0);
    void unmark(const QString &key);
    bool letMarksGo(const QString &key, bool all);
    void tryAgainAfterADay(const QString &key);
    void indexRematch(const Db &handle, const QString &key);
    void keepLatestNow(const QString &key);
    void countRefusal(const QString &key, Row row);
    int refusedOf(const QString &key, bool withMemory = true);
    void sayRefused(const QString &key, bool again = false);
    bool change(const QString &path, Kind kind, int value);
    void sayWritten(const QString &key);
    void rememberAddress(const QString &key);
    void carryTo(const Server &server);
    void sendNowPlaying(const Server &server, const QString &songId);
    using Done = std::function<void(QNetworkReply *, Answer, const QJsonObject &)>;
    QNetworkReply *post(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params, Done done, qint64 cap = kAnswerCap);
    void waitThenSend(const QString &key, bool lookFailed = false);
    bool editList(const QString &key, const QString &listId, Kind kind, const QString &name,
        const QStringList &songIds, QString *error);
    void sendList(const Server &server, const Row &row, bool again = false);
    void postList(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params,
        std::function<void(Answer, const QJsonObject &)> then);
    void sendNewList(const Server &server, const Row &row);
    void lookAtList(
        const Server &server, const Row &row, int count, const QString &countChanged, bool again);
    bool cameShort(const QString &key, const Row &row, const QJsonObject &list) const;
    using Then = std::function<void(Answer, const QJsonObject &)>;
    void askList(const Server &server, const QString &endpoint,
        const QList<std::pair<QString, QString>> &params, Then then);
    // The id of a list that is a copy, to how many songs it shows.
    using Copies = QHash<QString, int>;
    void lookAtCopies(const Server &server, const Row &row, const QStringList &ids,
        const QHash<QString, int> &counts, const Copies &copies,
        std::function<void(const std::optional<Copies> &, const QStringList &)> then);
    void countCopy(const Server &server, const Row &row, const QString &madeId, qsizetype unseen);
    void copyTaken(const QString &key, const Row &row, int count, qsizetype unseen);
    void sayCopies(const QString &key, const Row &row, qsizetype made);
    void sayBeside(const QString &key, const Row &row, qsizetype others);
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
    void answered(const QString &key, Row sent, qint64 memId, Answer answer, bool notTaken);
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
        const bool marked = !d->states[key].marks.isEmpty();
        d->settle(key, waited ? 0 : kLastWriteBusyMs);
        d->takeOut(key, waited || marked ? 0 : kLastWriteBusyMs);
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
    for (const QString &key : d->states.keys()) {
        d->settle(key); // RM-REFUSED: before the confirmed rows go
        d->takeOut(key);
    }
    // RM-PLAYS (round 2): the address of each server of the snapshot is written beside its queue,
    // and the plays waiting under a name no longer in it, of the same address, are carried here.
    for (const Server &server : std::as_const(d->servers)) {
        if (!safeKey(server.key))
            continue;
        if (d->presence(server.key) == Presence::There)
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
        // All of them by one statement, or none: keys without the recording id they belong to
        // could later name another recording.
        const Db handle = queue(key, false);
        const std::optional<bool> column = handle.ok()
            ? columnThere(handle.db(), QStringLiteral("songs"), QStringLiteral("mbid"))
            : std::nullopt;
        if (column) {
            QSqlQuery look(handle.db());
            if (look.prepare(QStringLiteral("SELECT ") + kIdColumns
                    + (*column ? QStringLiteral(", mbid") : QStringLiteral(", NULL"))
                    + QStringLiteral(" FROM songs WHERE id = ?"))) {
                look.addBindValue(songId);
                if (look.exec() && look.next()) {
                    mem.row.albumId = look.value(0);
                    mem.row.album = look.value(1);
                    mem.row.albumArtist = look.value(2);
                    mem.row.disc = look.value(3);
                    mem.row.track = look.value(4);
                    mem.row.title = look.value(5);
                    mem.row.mbid = look.value(6);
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
    QList<RowId> refused;
    {
        const Db handle = queue(key, true, lastTry ? kLastWriteBusyMs : 0, lastTry);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            qint64 flightSeq = 0; // none is on its way (asked above)
            wrote = insertHeld(handle, state, &flightSeq, &refused);
            if (!QSqlQuery(handle.db())
                    .exec(wrote ? QStringLiteral("COMMIT") : QStringLiteral("ROLLBACK")))
                wrote = false;
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (wrote) {
        state.memory.clear();
        heldWritten(key, refused);
        rememberAddress(key);
    }
    sayWritten(key);
    if (!refused.isEmpty() && wrote)
        sayRefused(key); // the file has them now: they are kept
    return wrote;
}

// The plays held in memory, oldest first, into an open transaction. flightSeq is given the row of
// the one that is on its way, when one is.
bool Plays::Private::insertHeld(
    const Db &handle, const State &state, qint64 *flightSeq, QList<RowId> *refused) const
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
        if (!keepRecording(handle.db(), seq, row.mbid)
            || !keepRefusal(handle.db(), seq, row.tries, row.refused))
            return false;
        if (row.refused)
            refused->append({ seq, row.timeMs });
        if (state.memSending && mem.id == state.memSending)
            *flightSeq = seq;
    }
    return true;
}

// Plays held in memory and refused there are now marked rows of the file.
void Plays::Private::heldWritten(const QString &key, const QList<RowId> &refused)
{
    State &state = states[key];
    for (const RowId &row : refused) {
        state.markedNow.insert(row);
        state.refusedInFile.insert(row);
    }
}

// RM-REFUSED: the marks the file lacks, into an open transaction. A refused change with a newer one
// of its song and kind behind it is taken out instead. False when a look or a write failed.
bool Plays::Private::writeMarks(
    const Db &handle, const State &state, QList<RowId> *refused, QList<RowId> *gone) const
{
    for (const RowId &row : std::as_const(state.superseded)) {
        if (!removeRow(handle, row))
            return false;
        gone->append(row);
    }
    for (auto mark = state.marks.cbegin(); mark != state.marks.cend(); ++mark) {
        if (state.superseded.contains(mark.key()))
            continue;
        if (mark->refused && isChange(mark->kind)) {
            const std::optional<bool> newer = changeBehind(handle, *mark);
            if (!newer)
                return false;
            if (*newer) {
                if (!removeRow(handle, mark.key()))
                    return false;
                gone->append(mark.key());
                continue;
            }
        }
        QSqlQuery update(handle.db());
        if (!update.prepare(QStringLiteral(
                "UPDATE pending SET tries = ?, refused = ? WHERE seq = ? AND timeMs = ?")))
            return false;
        update.addBindValue(mark->tries);
        update.addBindValue(mark->refused ? 1 : 0);
        update.addBindValue(mark.key().first);
        update.addBindValue(mark.key().second);
        if (!update.exec())
            return false;
        if (mark->refused && update.numRowsAffected() > 0)
            refused->append(mark.key());
    }
    return true;
}

void Plays::Private::marksWritten(
    const QString &key, const QList<RowId> &refused, const QList<RowId> &gone)
{
    State &state = states[key];
    for (const RowId &row : refused)
        state.refusedInFile.insert(row);
    for (const RowId &row : gone)
        state.refusedInFile.remove(row);
    state.marks.clear();
    state.superseded.clear();
    if (state.marking)
        state.marking->stop();
}

// Write what a held file did not take. True when something was written now.
bool Plays::Private::settle(const QString &key, int busyMs)
{
    State &state = states[key];
    if (state.marks.isEmpty() && state.superseded.isEmpty())
        return false;
    QList<RowId> refused;
    QList<RowId> gone;
    bool wrote = false;
    {
        const Db handle = queue(key, false, busyMs);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            wrote = writeMarks(handle, state, &refused, &gone)
                && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!wrote)
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        }
    }
    if (wrote) {
        marksWritten(key, refused, gone);
        return true;
    }
    if (!closing) {
        if (!state.marking) {
            state.marking = new QTimer(owner);
            state.marking->setSingleShot(true);
            QObject::connect(state.marking, &QTimer::timeout, owner, [this, key] {
                if (settle(key))
                    sayRefused(key);
            });
        }
        if (!state.marking->isActive())
            state.marking->start(retryMs);
    }
    return false;
}

// RM-REFUSED: the next run. At its first completed sync the marks of earlier runs go and the
// counts stay; a file that does not take that is asked again at the next sync.
void Plays::Private::unmark(const QString &key)
{
    if (!states[key].unmarked)
        letMarksGo(key, false);
}

// The marks of the file go and the counts stay: those of earlier runs, or `all` of them. False
// when the file did not take it.
bool Plays::Private::letMarksGo(const QString &key, bool all)
{
    State &state = states[key];
    if (presence(key) == Presence::NotThere) {
        state.unmarked = true;
        state.letGoAt = nowMs();
        return true;
    }
    const Db handle = queue(key, false);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return false;
    const std::optional<QStringList> names = queueColumns(handle.db());
    bool wrote = names.has_value();
    QList<RowId> gone;
    if (wrote && !names->isEmpty()) {
        QSqlQuery marked(handle.db());
        wrote = marked.exec(QStringLiteral("SELECT seq, timeMs FROM pending WHERE refused = 1"));
        while (wrote && marked.next()) {
            const RowId row { marked.value(0).toLongLong(), marked.value(1).toLongLong() };
            if (all || !state.markedNow.contains(row))
                gone.append(row);
        }
        wrote = wrote && !marked.lastError().isValid();
        marked.finish();
        for (const RowId &row : std::as_const(gone)) {
            wrote = wrote
                && runWith(handle,
                    QStringLiteral("UPDATE pending SET refused = 0 WHERE seq = ? AND timeMs = ?"),
                    { row.first, row.second });
        }
    }
    wrote = wrote && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
    if (!wrote) {
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    state.unmarked = true;
    state.letGoAt = nowMs();
    for (const RowId &row : std::as_const(gone))
        state.refusedInFile.remove(row);
    return true;
}

// RM-REFUSED (round 2): in a run that lasts, what was set aside has one more try a day, with no
// sync. A clock that is now before the last time does not put it off: it is due.
void Plays::Private::tryAgainAfterADay(const QString &key)
{
    State &state = states[key];
    if (!state.letGoAt)
        return;
    const qint64 now = nowMs();
    if (now >= *state.letGoAt && now - *state.letGoAt < kDayMs)
        return;
    if (!letMarksGo(key, true))
        return; // a held file: at the next send
    for (Row &mark : state.marks)
        mark.refused = false;
    state.markedNow.clear();
    for (Mem &mem : state.memory)
        mem.row.refused = false;
    sayRefused(key);
}

// The keys of a re-match are looked up by an index. (No mbid column until an open has brought the
// file up: tried again then.)
void Plays::Private::indexRematch(const Db &handle, const QString &key)
{
    State &state = states[key];
    if (!handle.ok() || state.indexed)
        return;
    const bool byAlbum = runWith(handle,
        QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_album ON songs "
                       "(albumId, disc, track)"),
        { });
    const bool byTitle = runWith(handle,
        QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_title ON songs "
                       "(album, albumArtist, disc, track, title)"),
        { });
    const bool byRecording = runWith(handle,
        QStringLiteral("CREATE INDEX IF NOT EXISTS songs_rematch_mbid ON songs (mbid)"), { });
    state.indexed = byAlbum && byTitle && byRecording;
}

// A carry made before the catalogue had a song could know a song only by the id in the row.
void Plays::Private::keepLatestNow(const QString &key)
{
    State &state = states[key];
    if (!state.latestDue && state.latestAsked)
        return;
    const Db handle = queue(key, false);
    // The carry may have been an earlier run's, closed before its first sync. A queue nobody was
    // carried into is in the order the changes were made: the clock is not asked there.
    if (handle.ok() && !state.latestDue) {
        const std::optional<bool> records = tableThere(handle.db(), QStringLiteral("carried"));
        if (!records)
            return;
        if (*records) {
            QSqlQuery any(handle.db());
            if (!any.exec(QStringLiteral("SELECT 1 FROM carried LIMIT 1")))
                return;
            state.latestDue = any.next();
            if (any.lastError().isValid())
                return;
        }
        state.latestAsked = true;
        if (!state.latestDue)
            return;
    }
    indexRematch(handle, key);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    if (keepLatest(handle, { }) && QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT")))
        state.latestDue = false;
    else
        QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
}

// RM-REFUSED: the server did not take a row of the file. It is counted in the row; the third time
// it is marked, said, and the rows behind it go at once.
void Plays::Private::countRefusal(const QString &key, Row row)
{
    State &state = states[key];
    ++row.tries;
    row.refused = row.tries >= kRefusalsKept;
    const RowId id { row.seq, row.timeMs };
    state.marks.insert(id, row);
    if (row.refused)
        state.markedNow.insert(id);
    settle(key);
    if (!row.refused)
        return waitThenSend(key);
    sayRefused(key);
    sendNext(key);
}

// How many of a server's are kept as refused. A file that cannot be read is as last read.
int Plays::Private::refusedOf(const QString &key, bool withMemory)
{
    if (!safeKey(key))
        return 0;
    State &state = states[key];
    if (presence(key) != Presence::NotThere) {
        const Db handle = queue(key, false);
        const std::optional<QStringList> names
            = handle.ok() ? queueColumns(handle.db()) : std::nullopt;
        if (names && !names->contains(QLatin1String("refused"))) {
            state.refusedInFile.clear();
        } else if (names) {
            QSqlQuery marked(handle.db());
            if (marked.exec(QStringLiteral("SELECT seq, timeMs FROM pending WHERE refused = 1"))) {
                QSet<RowId> rows;
                while (marked.next())
                    rows.insert({ marked.value(0).toLongLong(), marked.value(1).toLongLong() });
                if (!marked.lastError().isValid())
                    state.refusedInFile = rows;
            }
        }
    }
    const QSet<RowId> apart = state.apart();
    int count = 0;
    for (const RowId &row : std::as_const(state.refusedInFile))
        count += state.confirmed.contains(row) || state.marks.contains(row)
                || state.superseded.contains(row)
            ? 0
            : 1;
    for (const RowId &row : apart)
        count += state.superseded.contains(row) || state.confirmed.contains(row) ? 0 : 1;
    for (const Mem &mem : std::as_const(state.memory))
        count += withMemory && mem.row.refused ? 1 : 0;
    return count;
}

void Plays::Private::sayRefused(const QString &key, bool again)
{
    if (closing)
        return;
    // Not those only memory has: they are not kept yet, and are notWritten's.
    const int count = refusedOf(key, false);
    State &state = states[key];
    if (count == state.refusedSeen && !(again && count > 0))
        return;
    state.refusedSeen = count;
    rowsOf(key); // RM-LOOK: a file held from here on is listed as it is now
    emit owner->notTaken(key, count);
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
        const Db look = queue(key, false);
        if (!look.ok()
            || songsMatching(look.db(), QStringLiteral("id = ?"), { songId }, nullptr).value_or(0)
                == 0)
            return false;
    }
    State &state = states[key];
    qint64 flightSeq = 0;
    QList<RowId> heldRefused;
    QList<RowId> marked;
    QList<RowId> gone;
    {
        const Db handle = queue(key, true);
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return false;
        const QString column
            = kind == Rating ? QStringLiteral("rating") : QStringLiteral("starred");
        // RM-REFUSED: a refused older change of this song goes as the newer one is made
        bool wrote = insertHeld(handle, state, &flightSeq, &heldRefused)
            && writeMarks(handle, state, &marked, &gone) && takeRefused(handle, kind, songId, &gone)
            && runWith(handle,
                QStringLiteral("UPDATE songs SET ") + column + QStringLiteral(" = ? WHERE id = ?"),
                { value, songId });
        // RM-REFUSED: a carry goes by the times of the changes. A clock set back must not make an
        // older one the later: a change is never earlier than one that waits here already.
        const std::optional<qint64> before = wrote ? lastChange(handle.db()) : std::nullopt;
        wrote = wrote && before;
        if (wrote) {
            QSqlQuery insert(handle.db());
            wrote = insert.prepare(
                QStringLiteral("INSERT INTO pending (songId, timeMs, kind, value, ") + kIdColumns
                + QStringLiteral(") SELECT id, ?, ?, ?, ") + kIdColumns
                + QStringLiteral(" FROM songs WHERE id = ?"));
            if (wrote) {
                insert.addBindValue(std::max(nowMs(), *before + 1));
                insert.addBindValue(int(kind));
                insert.addBindValue(value);
                insert.addBindValue(songId);
                wrote = insert.exec() && insert.numRowsAffected() == 1;
            }
            if (wrote) {
                const qint64 seq = insert.lastInsertId().toLongLong();
                const std::optional<QVariant> mbid = recordingOf(handle.db(), songId);
                wrote = mbid && keepRecording(handle.db(), seq, *mbid);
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
    marksWritten(key, marked, gone);
    heldWritten(key, heldRefused);
    rememberAddress(key);
    sayWritten(key);
    sayRefused(key);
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
    if (presence(key) == Presence::NotThere) { // never there in this run: no list to bring up
        state->moved.clear();
        return;
    }
    const Db handle = queue(key, false, busyMs);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    bool wrote = true;
    QList<RowId> out; // the confirmed rows this takes out: those alone are forgotten
    for (const RowId &row : std::as_const(state->confirmed)) {
        QSqlQuery remove(handle.db());
        wrote = remove.prepare(QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"));
        if (wrote) {
            remove.addBindValue(row.first);
            remove.addBindValue(row.second);
            wrote = remove.exec();
        }
        if (!wrote)
            break;
        if (remove.numRowsAffected() > 0)
            out.append(row);
    }
    // RM-LISTS (round 4): the catalogue's list, and the edits waiting behind the one sent
    const std::optional<QStringList> names = queueColumns(handle.db());
    const std::optional<bool> shows = tableThere(handle.db(), QStringLiteral("playlists"));
    wrote = wrote && names && shows; // not told: nothing is taken out or forgotten yet
    const bool hasBase = names && queueHasBase(*names);
    for (auto it = state->moved.constBegin(); wrote && it != state->moved.constEnd(); ++it) {
        for (const QString &before : it->before) {
            wrote = wrote
                && (!*shows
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
        if (const auto read = lastRead.find(key); read != lastRead.end())
            read->removeIf(
                [&out](const Row &row) { return out.contains({ row.seq, row.timeMs }); });
        for (const RowId &row : std::as_const(out))
            state->confirmed.remove(row);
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
    const Db handle = queue(key, false);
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
        const Db look = queue(donor, false);
        QSqlQuery any(look.db());
        if (!look.ok() || !any.exec(QStringLiteral("SELECT 1 FROM kept_lists LIMIT 1"))
            || !any.next())
            return;
    }
    const Db handle = queue(receiver, true);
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
        QList<Row> sent; // RM-REFUSED: changes the server has, their rows not yet out
    };
    QList<Donor> donors;
    QStringList names = QDir(remoteData).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(names.begin(), names.end(), numberOrderLess);
    for (const QString &name : names) {
        if (name == server.key || !safeKey(name) || serverFor(name)
            || presence(name) != Presence::There)
            continue;
        Donor donor;
        donor.key = name;
        {
            const Db handle = queue(name, false);
            if (!handle.ok())
                continue;
            // RM-LOOK: read in one state, which ends when the connection goes
            if (!QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN")))
                continue;
            QSqlQuery address(handle.db());
            if (!address.exec(QStringLiteral("SELECT address FROM queue_for LIMIT 1"))
                || !address.next() || address.value(0).toString() != want)
                continue;
            const std::optional<QList<Row>> rows = readRows(handle);
            const std::optional<bool> records = tableThere(handle.db(), QStringLiteral("carried"));
            if (!rows || !records) // not read whole: nothing is taken from it this time
                continue;
            donor.rows = *rows;
            if (*records) {
                QSqlQuery took(handle.db());
                if (!took.exec(QStringLiteral("SELECT donor, last FROM carried")))
                    continue;
                while (took.next())
                    donor.carried.insert(took.value(0).toString(), took.value(1).toLongLong());
                if (took.lastError().isValid())
                    continue;
            }
        }
        carryKept(name, server.key);
        if (!donor.rows.isEmpty()) {
            donor.inFile = true;
            donor.last = donor.rows.last().seq;
            // RM-PLAYS (round 4): a confirmed play is not carried; `last` still covers its seq.
            const Confirmed confirmed = confirmedOf(name);
            const auto known = states.constFind(name);
            QList<Row> left;
            for (Row row : std::as_const(donor.rows)) {
                if (isConfirmed(confirmed, row)) {
                    if (isChange(row.kind))
                        donor.sent.append(row);
                } else if (known == states.constEnd() || known->asMarked(row)) {
                    left.append(row); // RM-REFUSED: with the count and mark it has
                }
            }
            donor.rows = left;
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
    bool blind = false; // no song to look in: ids are all there is to go by
    QList<Donor> settled; // the donors whose file rows the receiving queue now has
    {
        const Db handle = queue(server.key, true);
        indexRematch(handle, server.key); // before the latest are looked for by those keys
        if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
            return;
        const auto giveUp = [&handle] { // nothing is moved: tried again later
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        };
        const std::optional<QStringList> names = queueColumns(handle.db());
        if (!names || !queueHasBase(*names)) // it could not be given the column, or not told
            return giveUp();
        // read under the lock: what this queue took from each donor already
        QHash<QString, qint64> known;
        QSqlQuery took(handle.db());
        if (!took.exec(QStringLiteral("SELECT donor, last FROM carried")))
            return giveUp();
        while (took.next())
            known.insert(took.value(0).toString(), took.value(1).toLongLong());
        if (took.lastError().isValid())
            return giveUp();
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
        if (!low.exec(QStringLiteral("SELECT min(seq) FROM pending")) || !low.next())
            return giveUp();
        if (!low.value(0).isNull())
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
                    || !keepRecording(handle.db(), seq, row.mbid)
                    || !keepRefusal(
                        handle.db(), seq, isListKind(row.kind) ? 0 : row.tries, row.refused)) {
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
        // RM-REFUSED: the owner's last word, whatever order the queues came in; a look that
        // fails carries nothing this time
        if (wrote) {
            QList<Row> sent;
            for (const Donor &donor : std::as_const(donors))
                sent.append(donor.sent);
            const std::optional<bool> holds = catalogueHoldsSongs(handle);
            blind = holds && !*holds;
            wrote = holds && keepLatest(handle, sent);
        }
        if (!QSqlQuery(handle.db())
                .exec(wrote ? QStringLiteral("COMMIT") : QStringLiteral("ROLLBACK")))
            wrote = false;
        if (!wrote)
            QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
    }
    if (!wrote)
        return; // nothing moved: the donors keep what they have
    if (blind)
        states[server.key].latestDue = true;
    rememberAddress(server.key); // at once, so this queue can be carried again in the same run
    // Only now are they taken out of their own queues (a crash between leaves a play on both: it
    // may count twice, never zero). A donor that cannot be emptied is tried again at the next
    // carry; its rows are not taken again, for the record above says they are here.
    for (const Donor &donor : std::as_const(donors)) {
        // RM-PLAYS (round 4): its rows and its own records go together or not at all: a record
        // left behind would take plays handed back later for plays it has had.
        const Db handle = queue(donor.key, false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            QList<RowId> out; // the rows that go: a confirmed one among them is then forgotten
            bool looked = true;
            if (donor.inFile) {
                QSqlQuery going(handle.db());
                looked = going.prepare(
                    QStringLiteral("SELECT seq, timeMs FROM pending WHERE seq <= ?"));
                if (looked) {
                    going.addBindValue(donor.last);
                    looked = going.exec();
                }
                while (looked && going.next())
                    out.append({ going.value(0).toLongLong(), going.value(1).toLongLong() });
                looked = looked && !going.lastError().isValid();
            }
            bool emptied = !donor.inFile
                || runWith(
                    handle, QStringLiteral("DELETE FROM pending WHERE seq <= ?"), { donor.last });
            // a file with no `carried` table has no record to let go of
            const std::optional<bool> records = tableThere(handle.db(), QStringLiteral("carried"));
            emptied = emptied && looked && records
                && (!*records || runWith(handle, QStringLiteral("DELETE FROM carried"), { }));
            if (emptied)
                emptied = QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT"));
            if (!emptied) {
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
            } else {
                if (const auto state = states.find(donor.key); state != states.end()) {
                    for (const RowId &row : std::as_const(out))
                        state->confirmed.remove(row);
                }
                say(donor.key, 0); // its songs that are gone are the receiver's to count
            }
        }
        if (donor.memory) {
            states[donor.key].memory.clear();
            sayWritten(donor.key);
        }
        if (const auto state = states.find(donor.key); state != states.end()) {
            state->marks.clear(); // they went with the rows
            state->superseded.clear();
        }
        sayRefused(donor.key);
    }
    // said here too, not only at the receiver's first sync: the sum never loses what was carried
    say(server.key, owner->keptCount(server.key));
    sayRefused(server.key);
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
    if (!safeKey(serverKey))
        return fail(none);
    if (d->presence(serverKey) != Presence::There) // gone meanwhile is not "none of them"
        return fail(d->wasThere.contains(serverKey) ? notSaved : none);
    Private::State &state = d->states[serverKey];
    qint64 flightSeq = 0;
    QList<RowId> heldRefused;
    {
        const Db handle = d->queue(serverKey, true);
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
        if (query.lastError().isValid())
            return undo(notSaved);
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
            && d->insertHeld(handle, state, &flightSeq, &heldRefused)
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
    d->heldWritten(serverKey, heldRefused);
    d->rememberAddress(serverKey);
    d->sayWritten(serverKey);
    d->sayRefused(serverKey);
    d->sendNext(serverKey);
    return true;
}

QList<Plays::KeptList> Plays::keptLists(const QString &serverKey) const
{
    QList<KeptList> kept;
    if (!safeKey(serverKey))
        return kept;
    const Db handle = d->queue(serverKey, false);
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
        [this, flight, reply, whole, write, done = std::move(done), plays = owner, server, endpoint,
            key = server.key] {
            whole->stop();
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
            // RM-REFUSED: Navidrome's own error (40 to 44 are the key's, above), or a plain HTTP
            // error that will not mend itself. Everything else waits.
            const QString word = top.value(QStringLiteral("status")).toString();
            const bool own = word == QLatin1String("failed")
                && top.value(QStringLiteral("error"))
                       .toObject()
                       .value(QStringLiteral("code"))
                       .isDouble();
            top.remove(QStringLiteral("notTaken"));
            if (answer == Answer::Other
                && (own || (word.isEmpty() && refusal && !flight->timedOut)))
                top.insert(QStringLiteral("notTaken"), true);
            // RM-REACH: what was heard, read before `done` acts on it. Navidrome's answer has a
            // status of its own; none is no status at all, out of time, or a gateway's.
            const bool navidrome = !top.value(QStringLiteral("status")).toString().isEmpty();
            const bool none = !navidrome && !flight->tooBig
                && (flight->timedOut || status == 0 || (status >= 502 && status <= 504)
                    || reply->error() == QNetworkReply::TimeoutError
                    || reply->error() == QNetworkReply::OperationCanceledError);
            const bool heard = !reply->property(kLetGo).toBool() && (navidrome || none);
            // RM-REFUSED, RM-LISTS: what stands before Navidrome answers so for a server that is
            // down, or that it does not know yet. Such an answer counts only when Navidrome itself
            // answers a ping right after it; else it is as no answer. `reply` stays the one on its
            // way until then, so a server that is let go of meanwhile is minded.
            if (answer == Answer::Other && !navidrome && !flight->timedOut
                && (flight->tooBig || refusal || unreadable || broken)
                && endpoint != QLatin1String("ping") && !closing
                && !reply->property(kLetGo).toBool()) {
                if (heard)
                    emit plays->heard(key, navidrome, false);
                if (isRefused(key, server)) { // RM-AUTH: refused meanwhile: asked nothing more
                    done(reply, Answer::Refused, { });
                    reply->deleteLater();
                    return;
                }
                QNetworkReply *ping = post(server, QStringLiteral("ping"), { },
                    [reply, done, top](QNetworkReply *, Answer there, const QJsonObject &) {
                        done(reply, there == Answer::Refused ? there : Answer::Other,
                            there == Answer::Ok ? top : QJsonObject());
                        reply->deleteLater();
                    });
                if (!ping) { // not reached: as no answer
                    done(reply, answer, { });
                    reply->deleteLater();
                }
                return;
            }
            done(reply, answer, top);
            reply->deleteLater();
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

void Plays::Private::sendNext(const QString &key, bool force, bool waitEnded)
{
    // RM-REFUSED: the marks a held file did not take are written first, while a newer change that
    // was confirmed meanwhile is still in the file to be seen behind them
    if (settle(key))
        sayRefused(key);
    takeOut(key); // RM-PLAYS (round 4): tried again at every send, whatever comes of this one
    const std::optional<Server> server = serverFor(key);
    if (!server || !safeKey(key))
        return;
    State &state = states[key];
    flush(key); // RM-PLAYS (round 2): what the queue could not take is written at every try
    if (!state.sending && state.synced)
        tryAgainAfterADay(key);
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
    bool ask = false; // the play or Love chosen had no look made: the server is asked first
    int kept = 0;
    const qint64 now = nowMs();
    // What the looks find to be marked in the file, written after the last of them.
    QList<std::pair<QString, QList<QVariant>>> marks;
    // The oldest row of the queue to send, else the oldest play held in memory. False when a look
    // failed: nothing is then sent, from the file or from memory, said or marked (RM-LOOK).
    const auto choose = [&](const Db &handle) {
        bool looks = false; // a catalogue with no song looks nothing up
        if (handle.ok()) {
            const std::optional<bool> holds = catalogueHoldsSongs(handle);
            if (!holds)
                return false;
            looks = *holds;
            qint64 last = std::numeric_limits<qint64>::min();
            constexpr int kBatch = 16; // only the oldest rows a send needs are read
            while (!found) {
                const std::optional<QList<Row>> rows = readRowsAfter(handle, last, kBatch);
                if (!rows)
                    return false;
                for (Row row : *rows) {
                    last = row.seq;
                    if (isConfirmed(state.confirmed, row)) // the server has it (round 4)
                        continue;
                    if (!state.asMarked(row) || row.refused) // RM-REFUSED: not in this run
                        continue;
                    if (badTime(row, now)) // kept apart, never sent
                        continue;
                    if (row.kind < Play || row.kind > ListNew) // not a kind known here
                        continue;
                    if (isListKind(row.kind)) { // RM-LISTS: no time check
                        const std::optional<QList<Row>> songs = songRowsOf(row.listSongs);
                        if (!songs)
                            continue;
                        QStringList ids = idsOf(*songs);
                        if (looks) {
                            const std::optional<QStringList> matched
                                = matchedAgain(handle.db(), *songs, &row.gone);
                            if (!matched)
                                return false;
                            ids = *matched;
                        }
                        QList<Row> renamed = *songs;
                        for (qsizetype i = 0; i < renamed.size(); ++i)
                            renamed[i].songId = ids.at(i);
                        row.songRows = songRowsText(renamed);
                        row.listSongs = songsText(ids);
                        if (const auto base = baseOf(state.baseFrom(row))) {
                            row.baseName = base->first;
                            row.baseSongs = idsOf(base->second);
                            row.baseSongsNow = row.baseSongs;
                            if (looks) {
                                const std::optional<QStringList> matched
                                    = matchedAgain(handle.db(), base->second);
                                if (!matched)
                                    return false;
                                row.baseSongsNow = *matched;
                            }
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
                        if (outcome == Found::Failed)
                            return false;
                        if (outcome == Found::Missing) { // RM-PLAYS: kept, never sent
                            if (!row.kept)
                                marks.append(
                                    { QStringLiteral("UPDATE pending SET kept = 1 WHERE seq = ?"),
                                        { row.seq } });
                            ++kept;
                            continue;
                        }
                        if (outcome == Found::Again)
                            marks.append(
                                { QStringLiteral("UPDATE pending SET songId = ? WHERE seq = ?"),
                                    { row.songId, row.seq } });
                    }
                    // (HELD-PLAYS) a play of an id the server has not, or a Love of it, is
                    // answered ok and dropped
                    const bool byId = row.kind == Play || row.kind == Love;
                    if (byId && state.notOnServer.contains(row.songId)) {
                        if (!row.kept)
                            marks.append(
                                { QStringLiteral("UPDATE pending SET kept = 1 WHERE seq = ?"),
                                    { row.seq } });
                        ++kept;
                        continue;
                    }
                    ask = byId && !looks;
                    if (ask && row.kept) // not known to be there again until the answer
                        ++kept;
                    else if (row.kept) // its song is there again
                        marks.append({ QStringLiteral("UPDATE pending SET kept = 0 WHERE seq = ?"),
                            { row.seq } });
                    chosen = row;
                    found = true;
                    break;
                }
                if (rows->size() < kBatch)
                    break;
            }
            if (found) { // the rows after the one chosen keep the mark they had
                const std::optional<int> after
                    = keptAfter(handle, chosen.seq, now, state.confirmed, state.apart());
                if (!after)
                    return false;
                kept += *after;
            }
        }
        if (found || inWait)
            return true;
        // the queue has none to send: what it could not take is sent from memory, after its song is
        // looked for as a play of the file's is (RM-PLAYS, round 3): re-matched when its id has
        // gone, and neither sent nor dropped (held, to be written) when no song, or two, fit
        if (!looks) { // nothing to look in: the server is asked first
            if (const Mem *next = nextHeld(state, now)) {
                chosen = next->row;
                memId = next->id;
                found = ask = true;
            }
            return true;
        }
        for (Mem &mem : state.memory) {
            if (impossibleTime(mem.row.timeMs, now) || mem.row.refused)
                continue;
            Row row = mem.row;
            const Found outcome = lookFor(handle.db(), &row);
            if (outcome == Found::Failed)
                return false;
            if (outcome == Found::Missing || state.notOnServer.contains(row.songId))
                continue;
            if (outcome == Found::Again)
                mem.row.songId = row.songId;
            chosen = mem.row;
            memId = mem.id;
            found = true;
            break;
        }
        return true;
    };
    bool read = false;
    {
        const bool file = presence(key) != Presence::NotThere;
        const Db handle = queue(key, false);
        indexRematch(handle, key);
        // The file stands still from before the first look to after the last (RM-LOOK).
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN"))) {
            read = choose(handle);
            bool wrote = read;
            for (const auto &[sql, values] : std::as_const(marks))
                wrote = wrote && runWith(handle, sql, values);
            // marks the file does not take are found again at a later send
            if (!wrote || !QSqlQuery(handle.db()).exec(QStringLiteral("COMMIT")))
                QSqlQuery(handle.db()).exec(QStringLiteral("ROLLBACK"));
        } else if (!handle.ok() && !file) {
            read = choose(handle); // no file: only what is held in memory
        }
    }
    if (!read) { // as a server that is not reached: looked at again after the wait
        if (waitEnded)
            ++state.failedWaits;
        if (inWait)
            return;
        // the file was tried first; after enough waits a play held in memory goes by its own id
        if (state.failedWaits >= kWaitsBeforeById && sendHeldById(*server))
            return;
        waitThenSend(key, true);
        return;
    }
    state.failedWaits = 0;
    say(key, kept, force);
    if (inWait)
        return;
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
    if (ask)
        return askThenSend(*server, chosen, memId);
    submit(*server, chosen, memId);
}

// A play, a rating or a Love on its way; the caller has set `sending`, `memSending`, `flightSeq`.
void Plays::Private::submit(const Server &server, const Row &chosen, qint64 memId)
{
    const QString key = server.key;
    State &state = states[key];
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
    QNetworkReply *reply = post(server, endpoint, params,
        [this, key, chosen, memId](QNetworkReply *which, Answer answer, const QJsonObject &top) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            answered(key, chosen, memId, answer, top.value(QStringLiteral("notTaken")).toBool());
        });
    state.reply = reply;
    if (!reply) { // not reached at all: the same row again, after the wait
        state.sending = false;
        state.memSending = 0;
        waitThenSend(key);
    }
}

void Plays::Private::waitThenSend(const QString &key, bool lookFailed)
{
    State &state = states[key];
    if (!state.retry) {
        state.retry = new QTimer(owner);
        state.retry->setSingleShot(true);
        QObject::connect(
            state.retry, &QTimer::timeout, owner, [this, key] { sendNext(key, false, true); });
    }
    // RM-LOOK: after a look that failed the next one comes out of step, up to a half later. A
    // coarse timer is put on full seconds: a program that locks the file in step with those would
    // be met at every try, though the file is free nearly all the time.
    state.retry->setTimerType(lookFailed ? Qt::PreciseTimer : Qt::CoarseTimer);
    state.retry->start(
        lookFailed ? retryMs + QRandomGenerator::global()->bounded(retryMs / 2 + 1) : retryMs);
}

void Plays::Private::answered(
    const QString &key, Row row, qint64 memId, Answer answer, bool notTaken)
{
    State &state = states[key];
    state.sending = false;
    state.memSending = 0;
    state.reply.clear();
    // A play sent from memory that a change has since written to the file is that row's from here.
    if (memId != 0 && state.flightSeq != 0) {
        row.seq = state.flightSeq;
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
            state.confirmed.insert({ row.seq, row.timeMs });
            state.marks.remove({ row.seq, row.timeMs });
            // RM-REFUSED: an older refused one the file has not marked yet is never sent after it
            for (auto mark = state.marks.cbegin(); isChange(row.kind) && mark != state.marks.cend();
                ++mark) {
                if (mark->refused && mark->kind == row.kind && mark->songId == row.songId
                    && mark->seq < row.seq)
                    state.superseded.insert(mark.key());
            }
            if (settle(key))
                sayRefused(key);
            takeOut(key);
        }
        if (row.kind == Play)
            emit owner->sent(key, row.songId, row.timeMs);
        sendNext(key);
        return;
    }
    if (answer == Answer::Refused) { // RM-AUTH: nothing more is asked; the queue is kept
        if (const std::optional<Server> server = serverFor(key))
            state.refused = *server;
        return;
    }
    if (notTaken && memId == 0)
        return countRefusal(key, row);
    if (notTaken) { // RM-REFUSED: a play held in memory is counted and kept in the same way
        for (Mem &mem : state.memory) {
            if (mem.id != memId)
                continue;
            mem.row.refused = ++mem.row.tries >= kRefusalsKept;
            if (!mem.row.refused)
                break;
            sayRefused(key);
            return sendNext(key);
        }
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

// RM-LOOK: a play held in memory goes by its own id once the looks have failed long enough. False
// when there is none to ask for.
bool Plays::Private::sendHeldById(const Server &server)
{
    State &state = states[server.key];
    const Mem *held = nextHeld(state, nowMs());
    if (!held)
        return false;
    const Mem mem = *held;
    // on its way from here: flush() leaves it, and a change that writes it sets flightSeq
    state.sending = true;
    state.memSending = mem.id;
    state.flightSeq = 0;
    askThenSend(server, mem.row, mem.id);
    return true;
}

// A play or a Love whose song no look was made for, of the file or held in memory (memId): the
// server is asked first whether it has the id (getSong), for it takes a play of an id it has not,
// and drops it. No key is looked by. The caller has set `sending`, `memSending`, `flightSeq`.
void Plays::Private::askThenSend(const Server &server, const Row &row, qint64 memId)
{
    const QString key = server.key;
    QNetworkReply *reply = post(
        server, QStringLiteral("getSong"), { { QStringLiteral("id"), row.songId } },
        [this, key, server, row, memId](
            QNetworkReply *which, Answer answer, const QJsonObject &top) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            State &state = states[key];
            state.reply.clear();
            // written to the file meanwhile: it is that row's now
            const bool written = memId != 0 && state.flightSeq != 0;
            const qint64 writtenSeq = state.flightSeq;
            if (answer == Answer::Ok && !written && !isRefused(key, server))
                return submit(server, row, memId);
            state.sending = false;
            state.memSending = 0;
            state.flightSeq = 0;
            if (answer == Answer::Refused) { // RM-AUTH: nothing more is asked
                state.refused = server;
                return;
            }
            // RM-REFUSED: for a row of the file, a refused question counts like a refused send
            if (!isGone(top) && top.value(QStringLiteral("notTaken")).toBool()
                && (memId == 0 || written)) {
                Row counted = row;
                if (written)
                    counted.seq = writtenSeq;
                return countRefusal(key, counted);
            }
            if (isGone(top)) { // kept; the next one has its turn
                state.notOnServer.insert(row.songId);
            } else if (answer != Answer::Ok) { // no answer, or another error: after the wait
                if (memId != 0) // a held one goes behind the others
                    state.badTurn.insert(memId, ++state.badTurns);
                return waitThenSend(key, memId != 0);
            }
            sendNext(key);
        },
        kListAnswerCap); // a song with many credits is a longer answer than a scrobble's
    State &state = states[key];
    state.reply = reply;
    if (!reply) { // not reached at all
        state.sending = false;
        state.memSending = 0;
        waitThenSend(key, memId != 0);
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

// Whether `these` are among `all`, in their order.
bool isAmong(const QStringList &these, const QStringList &all)
{
    qsizetype at = 0;
    for (const QString &id : these) {
        while (at < all.size() && all.at(at) != id)
            ++at;
        if (at++ >= all.size())
            return false;
    }
    return true;
}

// The songs of a copy that are sent: those chosen, less the ones that are nowhere.
QStringList sentSongs(const Row &row)
{
    QStringList songs = songsOf(row.listSongs).value_or(QStringList());
    songs.removeIf([&row](const QString &id) { return row.gone.contains(id); });
    return songs;
}

// getPlaylists' songCount of each list, or -1 where none is told.
QHash<QString, int> countsOf(const QJsonArray &all)
{
    QHash<QString, int> counts;
    for (const QJsonValue &each : all) {
        const QJsonObject list = each.toObject();
        counts.insert(list.value(QStringLiteral("id")).toVariant().toString(),
            list.value(QStringLiteral("songCount")).toInt(-1));
    }
    return counts;
}

// (LISTS-COUNT) Whether a list with this count can be a copy of these songs at all. An empty
// list counted as empty is not told from one the owner made, and is not taken for ours.
bool canBeCopy(int count, const QStringList &sent)
{
    return count != 0 || sent.isEmpty();
}

// (LISTS-COUNT round 2) How many of the sent songs a list shows if it is a copy, or nothing if it
// is not one. It is one when it holds every song sent, as often, whatever else is in it; or holds
// only songs that were sent, in their order. A list counted as longer than what was sent holds
// more than those, shown or not.
std::optional<int> heldOfCopy(const QStringList &shown, int count, const QStringList &sent)
{
    if (sent.isEmpty())
        return shown.isEmpty() && count <= 0 ? std::optional<int>(0) : std::nullopt;
    QStringList has = shown;
    QStringList wanted = sent;
    has.sort();
    wanted.sort();
    if (std::includes(has.cbegin(), has.cend(), wanted.cbegin(), wanted.cend()))
        return int(sent.size());
    if ((shown.isEmpty() && count <= 0) || count > sent.size() || !isAmong(shown, sent))
        return std::nullopt;
    return int(shown.size());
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
    const Db handle = queue(key, false);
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
void Plays::Private::sendList(const Server &server, const Row &row, bool again)
{
    if (row.kind == ListNew)
        return sendNewList(server, row);
    if (row.kind == ListDelete)
        return lookAtList(server, row, -1, QString(), false);
    const QString key = server.key;
    postList(server, QStringLiteral("getPlaylists"), { },
        [this, key, server, row, again](Answer answer, const QJsonObject &top) {
            const QJsonValue lists = top.value(QStringLiteral("playlists"));
            if (answer != Answer::Ok || !lists.isObject())
                return listAnswered(key, row, top);
            int count = -1; // not there, or not told
            QString countChanged; // the state of the list that count is of
            const QJsonArray all = lists.toObject().value(QStringLiteral("playlist")).toArray();
            for (const QJsonValue &each : all) {
                const QJsonObject list = each.toObject();
                if (list.value(QStringLiteral("id")).toVariant().toString()
                    == row.listId.toString()) {
                    count = list.value(QStringLiteral("songCount")).toInt(-1);
                    countChanged = list.value(QStringLiteral("changed")).toString();
                }
            }
            lookAtList(server, row, count, countChanged, again);
        });
}

// Every decision is made on this answer. count: getPlaylists' songCount, or -1; countChanged: the
// `changed` it gave with it.
void Plays::Private::lookAtList(
    const Server &server, const Row &row, int count, const QString &countChanged, bool again)
{
    const QString key = server.key;
    const QString listId = row.listId.toString();
    postList(server, QStringLiteral("getPlaylist"), { { QStringLiteral("id"), listId } },
        [this, key, server, row, listId, countChanged, again, counted = count](
            Answer answer, const QJsonObject &top) {
            if (answer != Answer::Ok && isGone(top))
                return listNotTaken(key, row, NotTaken::Gone);
            const QJsonObject list = top.value(QStringLiteral("playlist")).toObject();
            const QString changed = list.value(QStringLiteral("changed")).toString();
            // a `changed` that cannot be read is no check: the server's list stays
            if (answer != Answer::Ok || list.value(QStringLiteral("id")).toString() != listId
                || changed.isEmpty())
                return listAnswered(key, row, top);
            // (LISTS-COUNT) the count and the songs are of one state of the list: else both are
            // asked once more, and then the count is one that was not told
            int count = counted;
            if (count >= 0 && changed != countChanged) {
                if (!again)
                    return sendList(server, row, true);
                count = -1;
            }
            // (LISTS-COUNT) what is kept of the server's list has the count with the hidden songs
            QJsonObject theirs = list;
            theirs.remove(QStringLiteral("songCount"));
            if (count >= 0)
                theirs.insert(QStringLiteral("songCount"), count);
            Row seen = row;
            seen.seen = theirs;
            if (changed != states[key].from(listId, row.listChanged.toString())) {
                // the server has this very list: an edit whose answer was lost
                const bool asked = row.kind == ListReplace && isAsAsked(list, row);
                if (asked || (row.kind == ListReplace && isHalfRenamed(list, row))) {
                    // (N8A-LOCKS, round 3) not if it counts more songs than it shows: one that
                    // was not asked for is in it, its file missing (added by an edit whose answer
                    // was lost and taken out again, say)
                    // (LISTS-COUNT) with no count it is not called taken
                    if (count < 0)
                        return listNotTaken(key, row, NotTaken::Changed, theirs);
                    if (count > entriesOf(list).size())
                        return listNotTaken(key, row, NotTaken::Hidden, theirs);
                    if (asked)
                        return listTaken(key, row, changed);
                    return renameNext(server, seen, changed, *row.baseName);
                }
                return listNotTaken(key, row,
                    cameShort(key, row, list) ? NotTaken::CameShort : NotTaken::Changed, theirs);
            }
            if (list.value(QStringLiteral("readonly")).toBool())
                return listNotTaken(key, row, NotTaken::Refused, theirs);
            const bool asBegun = isAsBegun(list, row);
            if (row.kind == ListDelete)
                return asBegun ? writeList(server, seen, 0)
                               : listNotTaken(key, row, NotTaken::Changed, theirs);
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
                return listNotTaken(key, row, NotTaken::Hidden, theirs);
            if (!asBegun)
                return listNotTaken(key, row, NotTaken::Changed, theirs);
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
            const QJsonArray all = lists.toObject().value(QStringLiteral("playlist")).toArray();
            const QStringList named = namedLists(all, row.listName.toString());
            const QHash<QString, int> counts = countsOf(all);
            if (const std::optional<QStringList> before = songsOf(row.listChanged)) {
                QStringList fresh = named;
                fresh.removeIf([&before](const QString &id) { return before->contains(id); });
                const QStringList sent = sentSongs(row);
                // (LISTS-COUNT round 2) each new list is told by its songs, one with the count
                // sent too: the owner may have made or changed one meanwhile
                lookAtCopies(server, row, fresh, counts, { },
                    [this, key, server, row, counts, sent, fresh](
                        const std::optional<Copies> &copies, const QStringList &unread) {
                        if (isRefused(key, server)) // RM-AUTH: the row is kept, nothing asked
                            return;
                        if (!copies)
                            return;
                        State &state = states[key];
                        const bool once = state.sentOnce.value(row.seq, -1) == row.timeMs;
                        // a look that failed is made again after the wait, and is no try of the
                        // copy; after kListTries that list cannot be told. A list beside a copy
                        // sent once is the owner's: nothing waits for it
                        if (copies->isEmpty() || !once) {
                            bool again = false;
                            for (const QString &id : unread) {
                                const QString look = QString::number(row.seq) + u'/'
                                    + QString::number(row.timeMs) + u'/' + id;
                                again = ++state.unreadLooks[look] < kListTries || again;
                            }
                            if (again)
                                return listWaits(key);
                        }
                        // (every song gone from the server) one empty list may be the owner's
                        // own; two show that the copy comes out empty: never a third
                        const auto blank = std::count_if(fresh.cbegin(), fresh.cend(),
                            [&counts](const QString &id) { return counts.value(id, -1) == 0; });
                        if (copies->isEmpty() && blank > 1 && !once) {
                            if (blank < fresh.size())
                                sayBeside(key, row, fresh.size() - 1);
                            else
                                sayCopies(key, row, blank);
                            return copyTaken(key, row, 0, sent.size());
                        }
                        if (copies->isEmpty()) {
                            // (N8A-LOCKS) not there yet: a gateway may give up before Navidrome
                            // has made it
                            if (triesOf(key, row) < kListTries
                                && !state.lookedFor.contains(row.seq)) {
                                state.lookedFor.insert(row.seq);
                                return listWaits(key);
                            }
                            state.lookedFor.remove(row.seq);
                            state.sentOnce.remove(row.seq);
                            Row resend = row;
                            resend.sentAgain = true;
                            return writeList(server, resend, 0);
                        }
                        // the one that holds most of what was sent stands for the copy
                        QString best;
                        for (auto it = copies->cbegin(); it != copies->cend(); ++it) {
                            if (best.isEmpty() || it.value() > copies->value(best)
                                || (it.value() == copies->value(best)
                                    && counts.value(it.key(), -1) > counts.value(best, -1)))
                                best = it.key();
                        }
                        const int count = counts.value(best, -1);
                        const int held = copies->value(best);
                        // (round 3) it may have come out short, its answer lost with it
                        const qsizetype unseen = held >= sent.size()
                            ? 0
                            : std::max<qsizetype>(0, sent.size() - (count >= 0 ? count : held));
                        // (HELD-PLAYS) after one send the other may be the owner's
                        if (once ? copies->size() > 1 : copies->size() < fresh.size())
                            sayBeside(key, row, fresh.size() - 1);
                        else
                            sayCopies(key, row, copies->size());
                        copyTaken(key, row, count, unseen);
                    });
                return;
            } else {
                const Db handle = queue(key, false);
                if (!handle.ok()
                    || !runWith(handle,
                        QStringLiteral(
                            "UPDATE pending SET listChanged = ? WHERE seq = ? AND timeMs = ?"),
                        { songsText(named), row.seq, row.timeMs }))
                    return listWaits(key); // not sent before it can be told from a second one
                Row sent = row;
                sent.listChanged = songsText(named);
                states[key].sentOnce.insert(row.seq, row.timeMs);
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
            QString shortWords;
            // (LISTS-COUNT) this answer shows no song whose file is missing: a copy that shows
            // fewer than were sent is counted by getPlaylists, once it is confirmed
            const qsizetype unseen
                = told && row.kind == ListNew ? std::max<qsizetype>(0, asked - shown.size()) : 0;
            if (told && row.kind == ListReplace && !changed.isEmpty() && shown.size() < asked
                && !keepShort(key, &sent, changed, name.toString(row.listName.toString()), shown,
                    &shortWords))
                return;
            if (row.kind == ListNew && (unseen > 0 || row.sentAgain))
                return countCopy(
                    server, row, list.value(QStringLiteral("id")).toVariant().toString(), unseen);
            if (row.kind == ListReplace && name.isString() && !changed.isEmpty()
                && name.toString() != row.listName.toString()) {
                // Navidrome reads no name with a playlistId: the rename is a request of its own.
                // The row goes on from this `changed`, so that it can be sent whole again.
                if (!shortWords.isEmpty())
                    emit owner->listNotSent(key, shortWords);
                return renameNext(server, sent, changed, name.toString());
            }
            listTaken(key, sent, changed, 0, shortWords);
        });
    // the words for a short list differ when its songs were sent (cameShort)
    if (row.kind == ListReplace && states[key].reply)
        states[key].songsSent.insert(row.seq, row.timeMs);
}

// (LISTS-COUNT) One request about a copy. `then` gets every answer, a refused key and no answer
// among them, so that a copy already confirmed is never left without its words.
void Plays::Private::askList(const Server &server, const QString &endpoint,
    const QList<std::pair<QString, QString>> &params, Then then)
{
    const QString key = server.key;
    if (isRefused(key, server)) // RM-AUTH: asked nothing more
        return then(Answer::Refused, { });
    QNetworkReply *reply = post(
        server, endpoint, params,
        [this, key, server, then](QNetworkReply *which, Answer answer, const QJsonObject &top) {
            if (closing || states[key].reply != which)
                return; // an answer to a send that was let go of
            states[key].reply.clear();
            if (answer == Answer::Refused)
                states[key].refused = server;
            then(answer, top);
        },
        kListAnswerCap);
    states[key].reply = reply;
    if (!reply) // not reached at all
        then(Answer::Other, { });
}

// (LISTS-COUNT) Which of these new lists of the copy's name are copies of it: one getPlaylist
// each, one after another. `then` gets the copies, each with how many of the sent songs it shows,
// and the lists whose look failed; no copies at all when the key was refused.
void Plays::Private::lookAtCopies(const Server &server, const Row &row, const QStringList &ids,
    const QHash<QString, int> &counts, const Copies &copies,
    std::function<void(const std::optional<Copies> &, const QStringList &)> then)
{
    if (ids.isEmpty())
        return then(copies, { });
    const QString id = ids.first();
    const QStringList rest = ids.mid(1);
    const QStringList sent = sentSongs(row);
    const int count = counts.value(id, -1);
    if (!canBeCopy(count, sent))
        return lookAtCopies(server, row, rest, counts, copies, then);
    askList(server, QStringLiteral("getPlaylist"), { { QStringLiteral("id"), id } },
        [this, server, row, id, count, rest, sent, counts, copies, then](
            Answer answer, const QJsonObject &top) {
            const QString key = server.key;
            if (answer == Answer::Refused) { // the row stays as it is
                states[key].sending = false;
                states[key].listSeq = 0;
                return then(std::nullopt, { });
            }
            const QJsonObject list = top.value(QStringLiteral("playlist")).toObject();
            Copies found = copies;
            bool unread = false;
            if (answer == Answer::Ok && list.value(QStringLiteral("id")).toString() == id) {
                if (const std::optional<int> held = heldOfCopy(entriesOf(list), count, sent))
                    found.insert(id, *held);
            } else {
                unread = !isGone(top);
            }
            // one that failed does not end the looks at the others
            lookAtCopies(server, row, rest, counts, found,
                [id, unread, then](const std::optional<Copies> &all, const QStringList &failed) {
                    then(all, unread ? QStringList(id) + failed : failed);
                });
        });
}

void Plays::Private::sayCopies(const QString &key, const Row &row, qsizetype made)
{
    if (made > 1)
        emit owner->listNotSent(key,
            Plays::tr("\"%1\" was made %2 times on Navidrome: the first answer came too late. "
                      "Delete the ones you do not want.")
                .arg(row.listName.toString(), QString::number(made)));
}

// (LISTS-COUNT round 2) Other new lists of the copy's name that may be the copy, or the owner's.
void Plays::Private::sayBeside(const QString &key, const Row &row, qsizetype others)
{
    const QString name = row.listName.toString();
    if (others == 1)
        emit owner->listNotSent(key,
            Plays::tr("\"%1\" was made on Navidrome. Another new list of that name is there "
                      "too: look which one you want to keep.")
                .arg(name));
    else if (others > 1)
        emit owner->listNotSent(key,
            Plays::tr("\"%1\" was made on Navidrome. %2 other new lists of that name are there "
                      "too: look which ones you want to keep.")
                .arg(name, QString::number(others)));
}

// (LISTS-COUNT) A copy the server has. unseen: how many of the sent songs it does not show;
// count: getPlaylists' songCount of it, or -1. Only the count tells a song that is gone from one
// whose file is missing: with none, neither is claimed.
void Plays::Private::copyTaken(const QString &key, const Row &row, int count, qsizetype unseen)
{
    if (unseen <= 0)
        return listTaken(key, row, QString());
    if (count >= 0)
        return listTaken(
            key, row, QString(), std::max<qsizetype>(0, sentSongs(row).size() - count));
    const qsizetype missing = row.gone.size() + unseen;
    const QString name = row.listName.toString();
    listTaken(key, row, QString(), 0,
        missing == 1
            ? Plays::tr("\"%1\" was made on Navidrome, which shows it without 1 of its songs.")
                  .arg(name)
            : Plays::tr("\"%1\" was made on Navidrome, which shows it without %2 of its songs.")
                  .arg(name)
                  .arg(missing));
}

// (N8A-LOCKS, round 2; LISTS-COUNT) A copy that was answered ok and needs one more getPlaylists:
// it shows fewer songs than were sent, or it was sent again and an earlier send may have been
// made after the last look for it. It is confirmed first, so it is taken whatever this look
// gives; more than one copy is said.
void Plays::Private::countCopy(
    const Server &server, const Row &row, const QString &madeId, qsizetype unseen)
{
    const QString key = server.key;
    states[key].confirmed.insert({ row.seq, row.timeMs });
    takeOut(key);
    askList(server, QStringLiteral("getPlaylists"), { },
        [this, key, server, row, madeId, unseen](Answer answer, const QJsonObject &top) {
            const QJsonValue lists = top.value(QStringLiteral("playlists"));
            if (answer != Answer::Ok || !lists.isObject())
                return copyTaken(key, row, -1, unseen);
            const QJsonArray all = lists.toObject().value(QStringLiteral("playlist")).toArray();
            const QHash<QString, int> counts = countsOf(all);
            const int count = counts.value(madeId, -1);
            QStringList others = namedLists(all, row.listName.toString());
            const bool madeThere = others.contains(madeId);
            const std::optional<QStringList> before = songsOf(row.listChanged);
            others.removeIf(
                [&](const QString &id) { return id == madeId || !before || before->contains(id); });
            if (!row.sentAgain || others.isEmpty())
                return copyTaken(key, row, count, unseen);
            lookAtCopies(server, row, others, counts, { },
                [this, key, row, count, unseen, madeThere, others, counts](
                    const std::optional<Copies> &copies, const QStringList &) {
                    // (LISTS-COUNT round 2) a second send never goes unsaid: a list that is
                    // no copy, or cannot be looked at, is told of too. Ours came out empty:
                    // so did the other new empty ones
                    const auto alike
                        = std::count_if(others.cbegin(), others.cend(), [&](const QString &id) {
                              return (copies && copies->contains(id))
                                  || (count == 0 && counts.value(id, -1) == 0);
                          });
                    if (alike == others.size())
                        sayCopies(key, row, alike + (madeThere ? 1 : 0));
                    else
                        sayBeside(key, row, others.size());
                    copyTaken(key, row, count, unseen);
                });
        });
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
        [this, key, server, row, listId, songsThere, held](Answer answer, const QJsonObject &top) {
            if (answer != Answer::Ok) {
                if (isGone(top))
                    return listNotTaken(key, row, NotTaken::Gone);
                return writeAnswered(server, row, top, songsThere);
            }
            postList(server, QStringLiteral("getPlaylist"), { { QStringLiteral("id"), listId } },
                [this, key, row, listId, held](Answer read, const QJsonObject &now) {
                    const QJsonObject list = now.value(QStringLiteral("playlist")).toObject();
                    const bool ours = read == Answer::Ok && isAsAsked(list, row);
                    // (LISTS-COUNT) emptied, and songs are in it all the same
                    QString words;
                    const qsizetype left = entriesOf(list).size();
                    if (read == Answer::Ok && held > 0 && left > 0
                        && list.value(QStringLiteral("id")).toString() == listId
                        && songsOf(row.listSongs).value_or(QStringList()).isEmpty()) {
                        const QString name = row.listName.toString();
                        words = left == 1
                            ? Plays::tr("\"%1\" was emptied on Navidrome, but songs were added "
                                        "to it meanwhile: it still has 1 song.")
                                  .arg(name)
                            : Plays::tr("\"%1\" was emptied on Navidrome, but songs were added "
                                        "to it meanwhile: it still has %2 songs.")
                                  .arg(name)
                                  .arg(left);
                    }
                    listTaken(key, row,
                        ours ? list.value(QStringLiteral("changed")).toString() : QString(), 0,
                        words);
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
    state.confirmed.insert({ row.seq, row.timeMs });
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
    if (row.kind == ListNew && shortWords.isEmpty() && missing > 0) {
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
std::optional<bool> newerWaits(
    const Db &handle, const QString &listId, qint64 seq, const Confirmed &confirmed)
{
    const std::optional<QList<Row>> rows = readRows(handle);
    if (!rows)
        return std::nullopt;
    return std::any_of(rows->cbegin(), rows->cend(), [&](const Row &row) {
        return (row.kind == ListReplace || row.kind == ListDelete) && row.seq != seq
            && row.listId.toString() == listId && !isConfirmed(confirmed, row);
    });
}

// RM-LISTS (round 3): the catalogue's list is made the server's, as getPlaylist gave it: put back
// when a delete had taken it out. A file that no sync has filled has no list to show.
bool showServerList(const Db &handle, const QJsonObject &list, bool partial)
{
    const QSqlDatabase db = handle.db();
    const std::optional<bool> lists = tableThere(db, QStringLiteral("playlists"));
    if (!lists || !*lists)
        return lists.has_value();
    const std::optional<bool> column
        = columnThere(db, QStringLiteral("playlists"), QStringLiteral("partial"));
    if (!column
        || (!*column
            && !runWith(
                handle, QStringLiteral("ALTER TABLE playlists ADD COLUMN partial INTEGER"), { })))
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
    const std::optional<bool> lists = tableThere(handle.db(), QStringLiteral("playlists"));
    if (!lists || !*lists)
        return lists.has_value(); // (N8A-LOCKS) no list to show
    return showList(handle.db(), listId, name, songIds)
        && runWith(handle, QStringLiteral("UPDATE playlists SET changed = ? WHERE id = ?"),
            { changed, listId });
}

// (LISTS-COUNT) One version is kept for one edit. `seq` and `timeMs` name the row of the queue a
// version is of; a kept one of this row, list and name that holds these songs stands for it (*held
// is then set, and nothing is added). The row's number alone never drops a version. A file made
// before gains the two columns; its versions have no row.
bool keepVersion(const Db &handle, const Row &row, const QString &keptName, bool *held = nullptr)
{
    if (!runWith(handle,
            QStringLiteral("CREATE TABLE IF NOT EXISTS kept_lists (seq INTEGER PRIMARY KEY "
                           "AUTOINCREMENT, playlistId TEXT, name TEXT, songs TEXT)"),
            { }))
        return false;
    const std::optional<QStringList> names = columnsOf(handle.db(), QStringLiteral("kept_lists"));
    if (!names)
        return false;
    for (const char *column : { "rowSeq", "rowTime" }) {
        if (!names->contains(QLatin1String(column), Qt::CaseInsensitive)
            && !runWith(handle,
                QStringLiteral("ALTER TABLE kept_lists ADD COLUMN %1 INTEGER")
                    .arg(QLatin1String(column)),
                { }))
            return false;
    }
    if (const std::optional<QStringList> these = songsOf(row.listSongs)) {
        QSqlQuery kept(handle.db());
        if (!kept.prepare(QStringLiteral("SELECT songs FROM kept_lists WHERE rowSeq = ? AND "
                                         "rowTime = ? AND playlistId = ? AND name = ?")))
            return false;
        kept.addBindValue(row.seq);
        kept.addBindValue(row.timeMs);
        kept.addBindValue(row.listId);
        kept.addBindValue(keptName);
        if (!kept.exec())
            return false;
        while (kept.next()) {
            const std::optional<QStringList> songs = songsOf(kept.value(0));
            if (songs && isAmong(*these, *songs)) {
                if (held)
                    *held = true;
                return true;
            }
        }
        if (kept.lastError().isValid())
            return false;
    }
    return runWith(handle,
        QStringLiteral("INSERT INTO kept_lists (playlistId, name, songs, rowSeq, rowTime) "
                       "VALUES (?, ?, ?, ?, ?)"),
        { row.listId, keptName, row.listSongs, row.seq, row.timeMs });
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
        const Db handle = queue(key, false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            const std::optional<bool> newer = newerWaits(handle, listId, row->seq, state.confirmed);
            wrote = newer && keepVersion(handle, *row, keptName)
                && runWith(handle,
                    QStringLiteral(
                        "UPDATE pending SET listSongs = ?, listChanged = ?, listBase = ? "
                        "WHERE seq = ? AND timeMs = ?"),
                    { next.songRows, changed, base, row->seq, row->timeMs })
                && (*newer || showAsWritten(handle, listId, name, shown, changed))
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
        const Db handle = queue(key, false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            const std::optional<bool> newer = newerWaits(handle, listId, row.seq, state.confirmed);
            wrote = newer
                && runWith(handle,
                    QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
                    { row.seq, row.timeMs })
                && (*newer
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
    bool held = false; // (LISTS-COUNT) this edit's version was kept, and said, already
    const bool deleted = row.kind == ListDelete && why == NotTaken::Gone;
    {
        const Db handle = queue(key, false);
        if (handle.ok() && QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            wrote = (row.kind == ListDelete || keepVersion(handle, row, keptName, &held))
                && runWith(handle,
                    QStringLiteral("DELETE FROM pending WHERE seq = ? AND timeMs = ?"),
                    { row.seq, row.timeMs });
            if (wrote && !theirs.isEmpty()) {
                const std::optional<bool> newer
                    = newerWaits(handle, listId, row.seq, state.confirmed);
                wrote = newer.has_value();
                if (newer && !*newer) {
                    shown = true;
                    const bool partial = why == NotTaken::Hidden
                        || theirs.value(QStringLiteral("songCount")).toInt()
                            > entriesOf(theirs).size();
                    wrote = showServerList(handle, theirs, partial);
                }
            }
            // (N8A-LOCKS) a delete that finds the list gone is done, whoever deleted it
            if (wrote && deleted) {
                const std::optional<bool> lists
                    = tableThere(handle.db(), QStringLiteral("playlists"));
                wrote = lists && (!*lists || hideList(handle.db(), listId));
            }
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
    // (LISTS-COUNT) its write came out short, and the list is as asked: nothing is said again
    if (held && why == NotTaken::Hidden && isAsAsked(theirs, row))
        return sendNext(key);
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
    if (!safeKey(key))
        return fail(notHeld);
    if (presence(key) != Presence::There) // gone meanwhile is not "not in the catalogue"
        return fail(wasThere.contains(key) ? notSaved : notHeld);
    State &state = states[key];
    qint64 flightSeq = 0;
    QList<RowId> heldRefused;
    {
        const Db handle = queue(key, true);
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
            return undo(list.lastError().isValid() ? notSaved : notHeld);
        const QString heldName = list.value(0).toString();
        const QString heldChanged = list.value(1).toString();
        const bool readonly = list.value(2).toInt() != 0;
        list.finish();
        if (readonly)
            return undo(Plays::tr("This playlist is read-only on Navidrome."));
        // RM-LISTS (round 3): the last sync saw that songs of it were hidden: the owner has not
        // seen them, and the whole new list would take them out. A delete is what he asked for.
        const std::optional<bool> column
            = columnThere(handle.db(), QStringLiteral("playlists"), QStringLiteral("partial"));
        if (!column)
            return undo(notSaved);
        QSqlQuery partial(handle.db());
        if (*column) {
            if (!partial.prepare(QStringLiteral("SELECT partial FROM playlists WHERE id = ?")))
                return undo(notSaved);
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
        if (!insertHeld(handle, state, &flightSeq, &heldRefused))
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
        if (shown.lastError().isValid())
            return undo(notSaved);
        shown.finish();
        QList<Row> shownSongs;
        const std::optional<QStringList> names = queueColumns(handle.db());
        if (!readSongRows(handle.db(), shownIds, &shownSongs) || !names || !queueHasBase(*names))
            return undo(notSaved);
        QVariant base = baseText(heldName, shownSongs);
        const std::optional<QList<Row>> rows = readRows(handle);
        if (!rows)
            return undo(notSaved);
        for (const Row &row : *rows) {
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
    heldWritten(key, heldRefused);
    rememberAddress(key);
    sayWritten(key);
    sendNext(key);
    return true;
}

// RM-LOOK: a queue that cannot be read is as it was last read in this run, not empty.
QList<Row> Plays::Private::rowsOf(const QString &key)
{
    if (presence(key) == Presence::NotThere) {
        lastRead.remove(key);
        return { };
    }
    const Db handle = queue(key, false);
    if (const std::optional<QList<Row>> rows = readRows(handle))
        lastRead.insert(key, *rows);
    return lastRead.value(key);
}

QList<PendingPlay> Plays::waiting(const QString &serverKey) const
{
    QList<PendingPlay> out;
    if (!safeKey(serverKey))
        return out;
    const qint64 now = d->nowMs();
    const Confirmed confirmed = d->confirmedOf(serverKey);
    const QList<Row> rows = d->rowsOf(serverKey);
    const auto state = d->states.constFind(serverKey);
    for (Row row : rows) {
        if (!isConfirmed(confirmed, row) && (state == d->states.constEnd() || state->asMarked(row)))
            out.append({ row.songId, row.timeMs, row.kept || row.refused || badTime(row, now) });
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
    const Db handle = queue(key, false);
    if (!handle.ok() || !QSqlQuery(handle.db()).exec(QStringLiteral("BEGIN IMMEDIATE")))
        return;
    QSet<QString> waits;
    const std::optional<QList<Row>> rows = readRows(handle);
    if (rows) {
        for (const Row &row : *rows) {
            if ((row.kind == ListReplace || row.kind == ListDelete)
                && !isConfirmed(state.confirmed, row))
                waits.insert(row.listId.toString());
        }
    }
    bool wrote = rows.has_value();
    for (auto it = state.written.constBegin(); wrote && it != state.written.constEnd(); ++it) {
        QSqlQuery held(handle.db());
        wrote = held.prepare(QStringLiteral("SELECT changed FROM playlists WHERE id = ?"));
        if (!wrote)
            break;
        held.addBindValue(it.key());
        wrote = held.exec();
        if (!wrote)
            break;
        if (!held.next()) {
            wrote = !held.lastError().isValid();
            continue;
        }
        if (!it->before.contains(held.value(0).toString()))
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
    if (!d->states[serverKey].letGoAt) // the day of the first try again begins with the run
        d->states[serverKey].letGoAt = d->nowMs();
    d->states[serverKey].notOnServer.clear(); // (HELD-PLAYS) the catalogue is new
    if (safeKey(serverKey))
        d->presence(serverKey); // a sync has just written it: it was there in this run
    if (safeKey(serverKey)) {
        d->settle(serverKey);
        d->unmark(serverKey);
        d->keepLatestNow(serverKey);
    }
    d->showWritten(serverKey);
    d->sayRefused(serverKey, true); // RM-REFUSED: said again after each completed sync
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
    const qint64 now = d->nowMs();
    const Confirmed confirmed = d->confirmedOf(serverKey);
    const QList<Row> rows = d->rowsOf(serverKey);
    const auto state = d->states.constFind(serverKey);
    for (Row row : rows) { // an impossible time is apart, and a refused one
        if (!isConfirmed(confirmed, row) && (state == d->states.constEnd() || state->asMarked(row)))
            kept += row.kept && !row.refused && !badTime(row, now) ? 1 : 0;
    }
    return kept;
}

int Plays::refusedCount(const QString &serverKey) const
{
    return d->refusedOf(serverKey);
}

QString Plays::notTakenWords(int count)
{
    if (count <= 0)
        return { };
    if (count == 1)
        return tr("Navidrome did not take 1 play or rating: it is kept, and tried again later");
    return tr("Navidrome did not take %1 plays or ratings: they are kept, and tried again later")
        .arg(count);
}

QString Plays::statusWords(int notWritten, int notTaken, int notSent)
{
    QStringList said { notWrittenWords(notWritten), notTakenWords(notTaken),
        notSentWords(notSent) };
    said.removeAll(QString());
    return said.join(QStringLiteral(". "));
}

QString Plays::notWrittenWords(int count)
{
    if (count <= 0)
        return { };
    if (count == 1)
        return tr("1 play could not be saved: it is sent as soon as it can be, and lost if "
                  "linuxBee closes first");
    return tr("%1 plays could not be saved: they are sent as soon as they can be, and lost if "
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
