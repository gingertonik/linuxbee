#include "remote/remote.h"

#include "remote/guard.h"
#include "remote/remote_p.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>

// RM-x: docs/spec/remote.md. Nothing in this file prints a request: the API key is in the form body
// of every request (RM-AUTH, a POST) and in no other place (RM-SECRET), so no address holds it, and
// a QNetworkReply's errorString is never put in a message.
namespace linuxbee::remote {

namespace {

const QString uriScheme = QStringLiteral("navidrome://");
const QString uriMiddle = QStringLiteral("/song/");

QString hostOf(const QUrl &url)
{
    QString host = url.host();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')))
        host = host.mid(1, host.size() - 2);
    return host;
}

// A JSON number as the int it is stored as; one that does not fit is stored as 0, as QJsonValue's
// own toInt() does.
int intOf(double number)
{
    if (!(number >= double(std::numeric_limits<int>::min())
            && number <= double(std::numeric_limits<int>::max())))
        return 0;
    return int(number);
}

qint64 sizeOf(double number)
{
    if (!(number >= 0 && number <= 9007199254740992.0))
        return 0;
    return qint64(number);
}

}

QString songUri(const QString &serverKey, const QString &songId)
{
    return uriScheme + serverKey + uriMiddle + songId;
}

bool isRemote(const QString &path)
{
    return parseSongUri(path).has_value();
}

// RM-GUARD (N-3 round 2): the scheme, in any case, however percent-encoded. The text is decoded
// until it no longer changes (each pass that changes it makes it shorter, so this ends), then
// asked whether it starts with `navidrome:`.
bool claimsRemote(const QString &text)
{
    // RM-KEPT (N-9b2): a kept copy is no file of the library. Asked of the text as it is, since a
    // file's name may hold a `%`.
    if (isKeptCopy(text))
        return true;
    // RM-GUARD (N-3L): every leading byte-order mark (U+FEFF) is not part of the text, so the rule
    // does not rest on Qt's conversion dropping one. A mark anywhere else stays part of the text.
    qsizetype first = 0;
    while (first < text.size() && text.at(first) == QChar(0xFEFF))
        ++first;
    QString decoded = text.mid(first);
    for (;;) {
        const QString next = QUrl::fromPercentEncoding(decoded.toUtf8());
        if (next == decoded)
            break;
        decoded = next;
    }
    return decoded.startsWith(QLatin1String("navidrome:"), Qt::CaseInsensitive);
}

std::optional<std::pair<QString, QString>> parseSongUri(const QString &uri)
{
    if (!uri.startsWith(uriScheme))
        return std::nullopt;
    const QString rest = uri.mid(uriScheme.size());
    // The key holds no '/', so the first one ends it.
    const qsizetype slash = rest.indexOf(QLatin1Char('/'));
    if (slash <= 0 || !rest.mid(slash).startsWith(uriMiddle))
        return std::nullopt;
    const QString id = rest.mid(slash + uriMiddle.size());
    if (id.isEmpty())
        return std::nullopt;
    return std::make_pair(rest.left(slash), id);
}

bool httpAllowed(const QUrl &address)
{
    const QString host = hostOf(address);
    if (host.isEmpty())
        return false;
    const QString scheme = address.scheme().toLower();
    if (scheme == QLatin1String("https"))
        return true;
    if (scheme != QLatin1String("http"))
        return false;
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    QHostAddress ip;
    if (!ip.setAddress(host))
        return false;
    if (ip.isLoopback())
        return true;
    // 100.64.0.0/10 and fd7a:115c:a1e0::/48.
    if (ip.protocol() == QAbstractSocket::IPv4Protocol)
        return ip.isInSubnet(QHostAddress(QStringLiteral("100.64.0.0")), 10);
    return ip.isInSubnet(QHostAddress(QStringLiteral("fd7a:115c:a1e0::")), 48);
}

// ---------------------------------------------------------------------------------------------
// What the sync and the check share (remote_p.h)

namespace detail {

QString httpProblem(const QUrl &address)
{
    const QString host = hostOf(address);
    const QString scheme = address.scheme().toLower();
    if (host.isEmpty() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
        return QStringLiteral("The address of Navidrome is not an http or https address.");
    if (!httpAllowed(address))
        return QStringLiteral(
            "Navidrome at %1 is reached over https only: plain http is for this computer "
            "and the tailnet.")
            .arg(host);
    return { };
}

QString addressProblem(const QUrl &address)
{
    const QString host = hostOf(address);
    // Set and empty is this machine only, never "anything" (RM-ONLY, round 2).
    if (qEnvironmentVariableIsSet("LINUXBEE_REMOTE_ONLY")) {
        const QByteArray only = qgetenv("LINUXBEE_REMOTE_ONLY");
        QStringList names = QString::fromLocal8Bit(only).split(QLatin1Char(','));
        if (only.trimmed().isEmpty())
            names = { QStringLiteral("127.0.0.1"), QStringLiteral("::1"),
                QStringLiteral("localhost") };
        bool listed = false;
        for (const QString &entry : std::as_const(names)) {
            if (entry.trimmed().compare(host, Qt::CaseInsensitive) == 0 && !host.isEmpty())
                listed = true;
        }
        if (!listed)
            return QStringLiteral(
                "Navidrome at %1 is not reached: LINUXBEE_REMOTE_ONLY names other hosts.")
                .arg(host);
    }
    return httpProblem(address);
}

QUrl requestUrl(const QUrl &address, const QString &endpoint)
{
    // RM-AUTH: no query at all; the parameters go in the form body.
    QUrl url = address;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    url.setPath(path + QStringLiteral("/rest/") + endpoint + QStringLiteral(".view"));
    url.setQuery(QString());
    return url;
}

QByteArray formBody(const QString &apiKey, const QList<std::pair<QString, QString>> &params)
{
    // RM-AUTH: the API key and none of u, p, t, s.
    QList<std::pair<QString, QString>> all {
        { QStringLiteral("apiKey"), apiKey },
        { QStringLiteral("c"), QStringLiteral("linuxBee") },
        { QStringLiteral("v"), QStringLiteral("1.16.1") },
        { QStringLiteral("f"), QStringLiteral("json") },
    };
    all.append(params);
    QByteArray body;
    for (const auto &item : std::as_const(all)) {
        if (!body.isEmpty())
            body += '&';
        body += QUrl::toPercentEncoding(item.first) + '=' + QUrl::toPercentEncoding(item.second);
    }
    return body;
}

QNetworkRequest buildRequest(const QUrl &address, const QString &endpoint, int timeoutMs)
{
    QNetworkRequest request(requestUrl(address, endpoint));
    request.setHeader(QNetworkRequest::UserAgentHeader,
        QStringLiteral("linuxBee/") + QStringLiteral(LINUXBEE_VERSION));
    request.setHeader(
        QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    // The silence between two bytes is bounded here; the caller bounds the whole answer
    // (RM-TIMEOUT).
    request.setTransferTimeout(timeoutMs);
    // A redirect could lead to a host RM-ONLY and RM-HTTP did not judge: none is followed.
    request.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    return request;
}

}

// ---------------------------------------------------------------------------------------------
// The catalogue

namespace detail {
QString lossWordsOf(const Catalogue::Private &held);
}

namespace {

// RM-HELD: how long the catalogue waits for another program, on the window's thread.
constexpr int kHeldWaitMs = 500;
// RM-HELD: how long an open and canWrite() wait. linuxBee's own work holds the file for some ms at
// most.
constexpr int kLookWaitMs = 100;

// SQLite's primary result code (the low byte of an extended one); 0 when there is none.
int codeOf(const QSqlError &error)
{
    bool number = false;
    const int code = error.nativeErrorCode().toInt(&number);
    return number ? code & 0xff : 0;
}

// SQLite's BUSY (5) and LOCKED (6).
bool isBusy(const QSqlError &error)
{
    const int code = codeOf(error);
    if (code == 5 || code == 6)
        return true;
    const QString words = error.text();
    return words.contains(QLatin1String("locked"), Qt::CaseInsensitive)
        || words.contains(QLatin1String("busy"), Qt::CaseInsensitive);
}

// CORRUPT (11) and NOTADB (26).
bool isDamage(const QSqlError &error)
{
    return codeOf(error) == 11 || codeOf(error) == 26;
}

// What a store loses the file by: READONLY, IOERR, CORRUPT, CANTOPEN and NOTADB. A full drive or a
// refused row is none of these.
bool losesTheFile(const QSqlError &error)
{
    const int code = codeOf(error);
    return code == 8 || code == 10 || code == 14 || isDamage(error);
}

}

struct Catalogue::Private {
    QString connection;
    QString serverKey;
    QString path; // the one asked for last
    QString seenPath; // RM-HELD: where a file was found or made; outlives a failed open
    Trouble trouble = Trouble::None;
    bool damaged = false; // the loss was CORRUPT or NOTADB

    struct Song {
        QString id, title, artist, album, albumId, albumArtist, genre, suffix;
        QString mbid; // RM-MBID: the recording's id; not a column of songColumns
        int track = 0, disc = 0, year = 0, duration = 0, bitRate = 0, samplingRate = 0,
            channelCount = 0, rating = 0, playCount = 0;
        bool starred = false;
        qint64 size = 0;
    };
    struct Album {
        QString id, name, artist;
        int year = 0, songCount = 0;
    };
    struct Playlist {
        QString id, name, owner, changed;
        bool readonly = false;
        // RM-LISTS (round 3): getPlaylists counts more songs than getPlaylist showed: Navidrome
        // leaves out those whose files it cannot find just now
        bool partial = false;
        QStringList songs;
    };
    struct Everything {
        QList<Song> songs;
        QList<Album> albums;
        QList<Playlist> playlists;
    };

    QSqlDatabase database() const { return QSqlDatabase::database(connection, false); }
    bool isOpen() const { return !connection.isEmpty() && database().isOpen(); }
    int count(const QString &table);
    void close();
    // The file cannot be used: closed until open() is called again. No query of this connection
    // may be alive here.
    void lose(const QSqlError &error);
    // What a read, or canWrite(), met: any failure that is not "busy" loses the file.
    void met(const QSqlError &error);
    // RM-SYNC: one transaction; nothing stored on any failure. `removed` counts songs;
    // `playlistsRemoved` counts playlists removed or emptied. (round 4) `hold`: write what was read
    // and remove nothing (no song, album or playlist); a playlist that was read is replaced.
    // `address` (its key) is written with them: whose catalogue it is (RM-STORE).
    bool store(const Everything &all, const QString &address, bool hold, int *removed,
        int *playlistsRemoved, QString *error);
    // The transaction of store(); `failed` is what the database said when it did not go through.
    bool write(const Everything &all, const QString &address, bool hold, int *removed,
        int *playlistsRemoved, QString *error, QSqlError *failed);
};

namespace {

std::atomic<int> nextConnection { 1 };

// The sync stores through the catalogue it was given, and the header lets no other class reach a
// catalogue's private part: each catalogue lists itself here while it lives.
std::mutex registryLock;
QHash<const Catalogue *, Catalogue::Private *> &registry()
{
    static QHash<const Catalogue *, Catalogue::Private *> all;
    return all;
}

Catalogue::Private *privateOf(const Catalogue *catalogue)
{
    std::lock_guard<std::mutex> hold(registryLock);
    return registry().value(catalogue, nullptr);
}

}

namespace detail {

QString lossWordsOf(const Catalogue::Private &held)
{
    return held.damaged ? Catalogue::damagedWords(held.path) : Catalogue::lostWords();
}

QString lossWords(const Catalogue &catalogue)
{
    const Catalogue::Private *held = privateOf(&catalogue);
    return held ? lossWordsOf(*held) : Catalogue::lostWords();
}

}

namespace {

// The songs in one statement's order of columns.
const QString songColumns = QStringLiteral(
    "id, title, artist, album, albumId, albumArtist, genre, suffix, track, disc, year, duration, "
    "bitRate, samplingRate, channelCount, rating, playCount, starred, size");

// RM-MBID, the upgrade: `mbid` is added to `table` when the table is there without it.
bool addRecordingColumn(const QSqlDatabase &db, const QString &table, QSqlError *error)
{
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table))) {
        *error = query.lastError();
        return false;
    }
    bool there = false;
    bool has = false;
    while (query.next()) {
        there = true;
        has = has || query.value(1).toString() == QLatin1String("mbid");
    }
    if (query.lastError().isValid()) {
        *error = query.lastError();
        return false;
    }
    query.finish();
    if (!there || has)
        return true;
    if (query.exec(QStringLiteral("ALTER TABLE %1 ADD COLUMN mbid TEXT").arg(table)))
        return true;
    *error = query.lastError();
    return false;
}

// RM-HELD: whether makeSchema has anything to do, found by reading only. False when the file could
// not be read.
bool needsSchema(const QSqlDatabase &db, bool *needs, QSqlError *error)
{
    QSqlQuery query(db);
    auto broke = [&] {
        *error = query.lastError();
        return false;
    };
    if (!query.exec(QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table'")))
        return broke();
    QSet<QString> tables;
    while (query.next())
        tables.insert(query.value(0).toString());
    if (query.lastError().isValid())
        return broke();
    *needs = false;
    for (const char *table : { "songs", "albums", "playlists", "playlist_songs" })
        *needs = *needs || !tables.contains(QLatin1String(table));
    for (const char *table : { "songs", "pending" }) {
        if (!tables.contains(QLatin1String(table)))
            continue;
        if (!query.exec(QStringLiteral("PRAGMA table_info(%1)").arg(QLatin1String(table))))
            return broke();
        bool has = false;
        while (query.next())
            has = has || query.value(1).toString() == QLatin1String("mbid");
        if (query.lastError().isValid())
            return broke();
        *needs = *needs || !has;
    }
    if (!query.exec(QStringLiteral("PRAGMA user_version")) || !query.next())
        return broke();
    *needs = *needs || query.value(0).toInt() < 2;
    return true;
}

// RM-STORE, RM-MBID: the tables are made and a file of an older schema is brought to 2, all in one
// transaction. The columns are looked at whatever the number says (an older linuxBee set it back
// to 1), and a newer number stays.
bool makeSchema(const QSqlDatabase &db, QSqlError *error)
{
    QSqlQuery query(db);
    // the write lock first, so that the version read is the one that is written over
    if (!query.exec(QStringLiteral("BEGIN IMMEDIATE"))) {
        *error = query.lastError();
        return false;
    }
    auto run = [&](const QString &sql) {
        if (query.exec(sql))
            return true;
        *error = query.lastError();
        return false;
    };
    const QStringList tables {
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS songs (id TEXT PRIMARY KEY, title TEXT, artist TEXT, "
            "album TEXT, albumId TEXT, albumArtist TEXT, genre TEXT, suffix TEXT, track "
            "INTEGER, "
            "disc INTEGER, year INTEGER, duration INTEGER, bitRate INTEGER, samplingRate "
            "INTEGER, "
            "channelCount INTEGER, rating INTEGER, playCount INTEGER, starred INTEGER, size "
            "INTEGER, mbid TEXT)"),
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS albums (id TEXT PRIMARY KEY, name TEXT, artist TEXT, "
            "year INTEGER, songCount INTEGER)"),
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS playlists (id TEXT PRIMARY KEY, name TEXT, owner TEXT, "
            "changed TEXT, readonly INTEGER, partial INTEGER)"),
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS playlist_songs (playlistId TEXT, position INTEGER, "
            "songId TEXT, PRIMARY KEY (playlistId, position))"),
    };
    bool wrote = true;
    for (const QString &sql : tables)
        wrote = wrote && run(sql);
    wrote = wrote && addRecordingColumn(db, QStringLiteral("songs"), error)
        && addRecordingColumn(db, QStringLiteral("pending"), error)
        && run(QStringLiteral("PRAGMA user_version"));
    if (wrote) {
        wrote = query.next();
        const int version = wrote ? query.value(0).toInt() : 0;
        if (!wrote)
            *error = query.lastError();
        query.finish();
        if (wrote && version < 2)
            wrote = run(QStringLiteral("PRAGMA user_version = 2"));
    }
    wrote = wrote && run(QStringLiteral("COMMIT"));
    if (!wrote)
        QSqlQuery(db).exec(QStringLiteral("ROLLBACK"));
    return wrote;
}

}

int Catalogue::Private::count(const QString &table)
{
    if (!isOpen())
        return 0;
    int found = 0;
    QSqlError error;
    {
        QSqlQuery query(database());
        if (query.exec(QStringLiteral("SELECT COUNT(*) FROM ") + table) && query.next())
            found = query.value(0).toInt();
        error = query.lastError();
    }
    met(error);
    return found;
}

void Catalogue::Private::lose(const QSqlError &error)
{
    trouble = Trouble::Lost;
    damaged = isDamage(error);
    close();
}

void Catalogue::Private::met(const QSqlError &error)
{
    if (!error.isValid())
        trouble = Trouble::None;
    else if (isBusy(error))
        trouble = Trouble::Held;
    else
        lose(error);
}

void Catalogue::Private::close()
{
    if (connection.isEmpty())
        return;
    {
        QSqlDatabase db = QSqlDatabase::database(connection, false);
        if (db.isOpen())
            db.close();
    }
    QSqlDatabase::removeDatabase(connection);
    connection.clear();
}

bool Catalogue::Private::store(const Everything &all, const QString &address, bool hold,
    int *removed, int *playlistsRemoved, QString *error)
{
    if (!isOpen()) {
        if (error)
            *error = trouble == Trouble::Lost ? detail::lossWordsOf(*this)
                                              : QStringLiteral("The catalogue is not open.");
        return false;
    }
    QSqlError failed;
    if (write(all, address, hold, removed, playlistsRemoved, error, &failed)) {
        trouble = Trouble::None;
        return true;
    }
    // write()'s queries are gone: the connection can be closed.
    trouble = Trouble::None;
    if (isBusy(failed)) {
        trouble = Trouble::Held;
        if (error)
            *error = Catalogue::heldWords();
    } else if (losesTheFile(failed)) {
        lose(failed);
        if (error && damaged)
            *error = Catalogue::damagedWords(path);
    }
    return false;
}

bool Catalogue::Private::write(const Everything &all, const QString &address, bool hold,
    int *removed, int *playlistsRemoved, QString *error, QSqlError *failed)
{
    auto fail = [&](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    QSqlDatabase db = database();
    {
        // The write lock at the begin, where the wait is waited: a transaction that reads first is
        // refused at once.
        QSqlQuery begin(db);
        if (!begin.exec(QStringLiteral("BEGIN IMMEDIATE"))) {
            *failed = begin.lastError();
            return fail(QStringLiteral("The catalogue could not be written: ") + failed->text());
        }
    }
    auto undo = [&](const QString &words) {
        db.rollback();
        return fail(words);
    };
    auto broke = [&](const QSqlQuery &query) {
        *failed = query.lastError();
        return undo(QStringLiteral("The catalogue could not be written: ") + failed->text());
    };

    // Whose file this is. Made here and not at the open, which must not begin to need a write.
    bool marked = false; // this address is written
    bool another = false; // another's is
    {
        QSqlQuery query(db);
        if (!query.exec(
                QStringLiteral("CREATE TABLE IF NOT EXISTS catalogue_for (address TEXT NOT NULL)"))
            || !query.exec(QStringLiteral("SELECT address FROM catalogue_for")))
            return broke(query);
        while (query.next()) {
            marked = query.value(0).toString() == address;
            another = !marked;
        }
        if (query.lastError().isValid())
            return broke(query);
    }
    // Another server's songs are not this one's to hold back: a server whose every pass is held
    // would never have a catalogue of its own. A file with no address is this address's own. The
    // queue is not touched.
    if (hold && another) {
        for (const char *table : { "songs", "albums", "playlists", "playlist_songs" }) {
            QSqlQuery query(db);
            if (!query.exec(QStringLiteral("DELETE FROM ") + QLatin1String(table)))
                return broke(query);
        }
    }

    // The songs: what was there, then each song as read, then the ones not seen again.
    QSet<QString> before;
    {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("SELECT id FROM songs")))
            return broke(query);
        while (query.next())
            before.insert(query.value(0).toString());
        if (query.lastError().isValid())
            return broke(query);
    }
    QSet<QString> seen;
    {
        QSqlQuery query(db);
        if (!query.prepare(QStringLiteral("INSERT OR REPLACE INTO songs (") + songColumns
                + QStringLiteral(", mbid) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)")))
            return broke(query);
        for (const Song &s : all.songs) {
            seen.insert(s.id);
            query.addBindValue(s.id);
            query.addBindValue(s.title);
            query.addBindValue(s.artist);
            query.addBindValue(s.album);
            query.addBindValue(s.albumId);
            query.addBindValue(s.albumArtist);
            query.addBindValue(s.genre);
            query.addBindValue(s.suffix);
            query.addBindValue(s.track);
            query.addBindValue(s.disc);
            query.addBindValue(s.year);
            query.addBindValue(s.duration);
            query.addBindValue(s.bitRate);
            query.addBindValue(s.samplingRate);
            query.addBindValue(s.channelCount);
            query.addBindValue(s.rating);
            query.addBindValue(s.playCount);
            query.addBindValue(s.starred ? 1 : 0);
            query.addBindValue(s.size);
            query.addBindValue(s.mbid.isEmpty() ? QVariant() : QVariant(s.mbid)); // RM-MBID
            if (!query.exec())
                return broke(query);
        }
    }
    // Round 4: a pass that read fewer songs than the server counts removes nothing.
    int gone = 0;
    if (!hold) {
        QSqlQuery query(db);
        if (!query.prepare(QStringLiteral("DELETE FROM songs WHERE id = ?")))
            return broke(query);
        for (const QString &id : std::as_const(before)) {
            if (seen.contains(id))
                continue;
            query.addBindValue(id);
            if (!query.exec())
                return broke(query);
            ++gone;
        }
    }

    // What the playlists held before: a playlist removed, or emptied, is counted in the report.
    QSet<QString> listsBefore;
    QHash<QString, int> entriesBefore;
    {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("SELECT id FROM playlists")))
            return broke(query);
        while (query.next())
            listsBefore.insert(query.value(0).toString());
        if (query.lastError().isValid())
            return broke(query);
        if (!query.exec(QStringLiteral(
                "SELECT playlistId, COUNT(*) FROM playlist_songs GROUP BY playlistId")))
            return broke(query);
        while (query.next())
            entriesBefore.insert(query.value(0).toString(), query.value(1).toInt());
        if (query.lastError().isValid())
            return broke(query);
    }
    int listsGone = 0;
    QSet<QString> listsRead;
    for (const Playlist &p : all.playlists) {
        listsRead.insert(p.id);
        if (p.songs.isEmpty() && entriesBefore.value(p.id, 0) > 0) {
            // (N-1L) A held pass empties no playlist: it keeps its entries and is not counted.
            if (!hold)
                ++listsGone; // emptied
        }
    }
    if (!hold) {
        for (const QString &id : std::as_const(listsBefore)) {
            if (!listsRead.contains(id))
                ++listsGone; // removed
        }
    }

    // The albums and the playlists are the server's whole answer: what is stored is what was read,
    // unless removals are held (round 4): then what was read is written and nothing is cleared.
    if (!hold) {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("DELETE FROM albums"))
            || !query.exec(QStringLiteral("DELETE FROM playlists"))
            || !query.exec(QStringLiteral("DELETE FROM playlist_songs")))
            return broke(query);
    }
    {
        QSqlQuery query(db);
        if (!query.prepare(QStringLiteral("INSERT OR REPLACE INTO albums (id, name, artist, year, "
                                          "songCount) VALUES (?,?,?,?,?)")))
            return broke(query);
        for (const Album &a : all.albums) {
            query.addBindValue(a.id);
            query.addBindValue(a.name);
            query.addBindValue(a.artist);
            query.addBindValue(a.year);
            query.addBindValue(a.songCount);
            if (!query.exec())
                return broke(query);
        }
    }
    {
        QSqlQuery list(db);
        QSqlQuery entry(db);
        QSqlQuery clear(db);
        // RM-LISTS (round 3): a file made before gains the column, in this transaction
        if (!list.exec(QStringLiteral("PRAGMA table_info(playlists)")))
            return broke(list);
        bool hasPartial = false;
        while (list.next())
            hasPartial = hasPartial || list.value(1).toString() == QLatin1String("partial");
        if (list.lastError().isValid())
            return broke(list);
        list.finish();
        if (!hasPartial
            && !list.exec(QStringLiteral("ALTER TABLE playlists ADD COLUMN partial INTEGER")))
            return broke(list);
        if (!list.prepare(QStringLiteral("INSERT OR REPLACE INTO playlists (id, name, owner, "
                                         "changed, readonly, partial) VALUES (?,?,?,?,?,?)"))
            || !entry.prepare(QStringLiteral(
                "INSERT INTO playlist_songs (playlistId, position, songId) VALUES (?,?,?)"))
            || !clear.prepare(QStringLiteral("DELETE FROM playlist_songs WHERE playlistId = ?")))
            return broke(list.lastError().isValid() ? list
                    : entry.lastError().isValid()   ? entry
                                                    : clear);
        for (const Playlist &p : all.playlists) {
            // A playlist that was read has its entries replaced, held removals or not, unless it
            // came back empty while it held some and removals are held (N-1L): then it is kept.
            const bool keeps = hold && p.songs.isEmpty() && entriesBefore.value(p.id, 0) > 0;
            if (!keeps) {
                clear.addBindValue(p.id);
                if (!clear.exec())
                    return broke(clear);
            }
            list.addBindValue(p.id);
            list.addBindValue(p.name);
            list.addBindValue(p.owner);
            list.addBindValue(p.changed);
            list.addBindValue(p.readonly ? 1 : 0);
            list.addBindValue(p.partial ? 1 : 0);
            if (!list.exec())
                return broke(list);
            for (qsizetype i = 0; i < p.songs.size(); ++i) {
                entry.addBindValue(p.id);
                entry.addBindValue(int(i));
                entry.addBindValue(p.songs.at(i));
                if (!entry.exec())
                    return broke(entry);
            }
        }
    }
    if (!marked) {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("DELETE FROM catalogue_for"))
            || !query.prepare(QStringLiteral("INSERT INTO catalogue_for (address) VALUES (?)")))
            return broke(query);
        query.addBindValue(address);
        if (!query.exec())
            return broke(query);
    }
    // RM-RATE: a change still waiting is the owner's latest act, whatever the server said.
    QString why;
    if (!detail::reapplyWaitingChanges(db, &why, failed))
        return undo(QStringLiteral("The catalogue could not be written: ") + why);
    {
        // Not db.commit(): it drops SQLite's result code, and a reader alone makes this one busy.
        QSqlQuery commit(db);
        if (!commit.exec(QStringLiteral("COMMIT")))
            return broke(commit);
    }
    if (removed)
        *removed = gone;
    if (playlistsRemoved)
        *playlistsRemoved = listsGone;
    return true;
}

Catalogue::Catalogue()
    : d(std::make_unique<Private>())
{
    std::lock_guard<std::mutex> hold(registryLock);
    registry().insert(this, d.get());
}

Catalogue::~Catalogue()
{
    {
        std::lock_guard<std::mutex> hold(registryLock);
        registry().remove(this);
    }
    d->close();
}

bool Catalogue::open(const QString &databasePath, const QString &serverKey, QString *error)
{
    d->close();
    d->path = databasePath;
    d->trouble = Trouble::None;
    d->damaged = false;
    auto fail = [&](Trouble trouble, const QString &words) {
        d->trouble = trouble;
        if (error)
            *error = words;
        return false;
    };
    if (databasePath.isEmpty())
        return fail(Trouble::None, QStringLiteral("The catalogue has no file."));
    // RM-HELD: a file that was there is not made anew: its drive may have gone, and a new one
    // would lie under its mount point.
    const bool there = QFileInfo::exists(databasePath);
    if (!there && d->seenPath == databasePath)
        return fail(Trouble::Lost,
            QStringLiteral("The catalogue is not there just now, and is tried again."));
    const QFileDevice::Permissions ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    if (!there) {
        // The catalogue's own folder is made when it is missing.
        // RM-STORE: a folder made here is the owner's alone (0700); one that was there is left as
        // it is.
        const QString folder = QFileInfo(databasePath).absolutePath();
        QStringList madeHere;
        for (QString up = folder; !QFileInfo::exists(up); up = QFileInfo(up).absolutePath())
            madeHere.prepend(up);
        if (!QDir().mkpath(folder))
            return fail(Trouble::Lost,
                QStringLiteral("The folder of the catalogue could not be made: ") + folder);
        for (const QString &made : std::as_const(madeHere))
            QFile::setPermissions(
                made, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        // NewOnly: one that another program makes in this instant is opened, never emptied.
        QFile created(databasePath);
        if (created.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            created.close();
        else if (!QFileInfo::exists(databasePath))
            return fail(Trouble::Lost,
                QStringLiteral("The catalogue could not be made: ") + created.errorString());
    }
    d->seenPath = databasePath;
    // The file is made private before SQLite writes into it, and kept so.
    QFile::setPermissions(databasePath, ownerOnly);

    // A name of its own, so that the catalogue never meets the library's connection.
    const QString name
        = QStringLiteral("linuxbee-remote-catalogue-%1").arg(nextConnection.fetch_add(1));
    QSqlError met;
    bool making = false;
    bool opened = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(databasePath);
        db.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(kLookWaitMs));
        if (!db.open()) {
            met = db.lastError();
        } else {
            {
                // RM-HELD: a store's pages stay in memory until its commit. Written out earlier,
                // each row would wait for a reader anew, and half a second would be as long as it
                // stays.
                QSqlQuery query(db);
                opened = query.exec(QStringLiteral("PRAGMA cache_spill = OFF"));
                if (!opened)
                    met = query.lastError();
            }
            // RM-HELD: a look first, reading only; a file that is up to date asks for no write.
            bool needs = false;
            opened = opened && needsSchema(db, &needs, &met);
            if (opened && needs) {
                making = true;
                opened = makeSchema(db, &met);
            }
            if (opened) {
                // Open: its reads and stores wait longer than the open did.
                QSqlQuery query(db);
                opened = query.exec(QStringLiteral("PRAGMA busy_timeout = %1").arg(kHeldWaitMs));
                if (!opened)
                    met = query.lastError();
            }
            if (!opened)
                db.close();
        }
    }
    if (!opened) {
        QSqlDatabase::removeDatabase(name);
        if (isBusy(met))
            return fail(Trouble::Held, heldWords());
        if (isDamage(met)) {
            d->damaged = true;
            return fail(Trouble::Lost, damagedWords(databasePath));
        }
        return fail(Trouble::Lost,
            (making ? QStringLiteral("The catalogue could not be made: ")
                    : QStringLiteral("The catalogue could not be opened: "))
                + met.text());
    }
    QFile::setPermissions(databasePath, ownerOnly);
    d->connection = name;
    d->serverKey = serverKey;
    return true;
}

bool Catalogue::canWrite() const
{
    if (!d->isOpen())
        return false;
    // The drive went with it: SQLite would go on with the file it holds, at no path.
    if (!QFileInfo::exists(d->path)) {
        d->trouble = Trouble::Lost;
        d->damaged = false;
        d->close();
        return false;
    }
    QSqlError error;
    {
        QSqlDatabase db = d->database();
        QSqlQuery query(db);
        // Waits for linuxBee's own reads on other threads, no longer: a reader alone stops a store
        // at its commit, so EXCLUSIVE and not IMMEDIATE.
        if (!query.exec(QStringLiteral("PRAGMA busy_timeout = %1").arg(kLookWaitMs))) {
            error = query.lastError();
        } else if (!query.exec(QStringLiteral("BEGIN EXCLUSIVE"))) {
            error = query.lastError();
        } else {
            if (!query.exec(QStringLiteral("PRAGMA user_version")) || !query.next())
                error = query.lastError();
            query.finish();
            if (!query.exec(QStringLiteral("ROLLBACK")) && !error.isValid())
                error = query.lastError();
        }
        if (!query.exec(QStringLiteral("PRAGMA busy_timeout = %1").arg(kHeldWaitMs))
            && !error.isValid())
            error = query.lastError();
    }
    d->met(error);
    return !error.isValid();
}

QString Catalogue::heldWords()
{
    return QStringLiteral("The catalogue is in use by another program, and is tried again.");
}

Catalogue::Trouble Catalogue::trouble() const
{
    return d->trouble;
}

QString Catalogue::lostWords()
{
    return QStringLiteral("The catalogue cannot be used just now, and is tried again.");
}

QString Catalogue::damagedWords(const QString &databasePath)
{
    return QStringLiteral("The catalogue is damaged. Plays may be waiting in it, so linuxBee makes "
                          "no new one: ")
        + databasePath;
}

int Catalogue::songCount() const
{
    return d->count(QStringLiteral("songs"));
}

int Catalogue::albumCount() const
{
    return d->count(QStringLiteral("albums"));
}

int Catalogue::playlistCount() const
{
    return d->count(QStringLiteral("playlists"));
}

namespace {

// RM-TRACK, from the columns of songColumns.
LibraryTrack trackFrom(const QSqlQuery &q, const QString &serverKey)
{
    LibraryTrack t;
    t.path = songUri(serverKey, q.value(0).toString());
    t.category = QStringLiteral("Remote");
    t.missing = false;
    t.sizeBytes = q.value(18).toLongLong();
    t.playCount = q.value(16).toInt();
    t.tags.format = q.value(7).toString();
    t.tags.audio.durationMs = q.value(11).toInt() * 1000;
    t.tags.audio.bitrateKbps = q.value(12).toInt();
    t.tags.audio.sampleRateHz = q.value(13).toInt();
    t.tags.audio.channels = q.value(14).toInt();
    auto text = [&](const QString &field, int column) {
        const QString value = q.value(column).toString();
        if (!value.isEmpty())
            t.tags.fields.insert(field, QStringList { value });
    };
    auto number = [&](const QString &field, int column) {
        const int value = q.value(column).toInt();
        if (value > 0)
            t.tags.fields.insert(field, QStringList { QString::number(value) });
    };
    text(QStringLiteral("Title"), 1);
    text(QStringLiteral("Artist"), 2);
    text(QStringLiteral("Album"), 3);
    text(QStringLiteral("Album Artist"), 5);
    number(QStringLiteral("Track#"), 8);
    number(QStringLiteral("Disc#"), 9);
    number(QStringLiteral("Year"), 10);
    text(QStringLiteral("Genre"), 6);
    const int rating = q.value(15).toInt();
    if (rating >= 1 && rating <= 5)
        t.tags.fields.insert(QStringLiteral("Rating"), QStringList { QString::number(rating) });
    if (q.value(17).toInt() != 0)
        t.tags.fields.insert(QStringLiteral("Love"), QStringList { QStringLiteral("L") });
    return t;
}

}

QList<LibraryTrack> Catalogue::tracks() const
{
    QList<LibraryTrack> all;
    if (!d->isOpen())
        return all;
    QSqlError error;
    {
        QSqlQuery query(d->database());
        if (query.exec(QStringLiteral("SELECT ") + songColumns
                + QStringLiteral(" FROM songs ORDER BY rowid"))) {
            while (query.next())
                all.append(trackFrom(query, d->serverKey));
        }
        error = query.lastError(); // after the last row too
    }
    d->met(error);
    if (error.isValid())
        all.clear(); // part of a list is not the list
    return all;
}

std::optional<LibraryTrack> Catalogue::track(const QString &songId) const
{
    if (!d->isOpen())
        return std::nullopt;
    std::optional<LibraryTrack> found;
    QSqlError error;
    {
        QSqlQuery query(d->database());
        if (query.prepare(QStringLiteral("SELECT ") + songColumns
                + QStringLiteral(" FROM songs WHERE id = ?"))) {
            query.addBindValue(songId);
            if (query.exec() && query.next())
                found = trackFrom(query, d->serverKey);
        }
        error = query.lastError();
    }
    d->met(error);
    return found;
}

namespace {

// RM-PLAY: how long a read waits out a writer, at the open, the prepare and the step alike.
constexpr int kReadWaitMs = 2000;
std::atomic<int> nextReadConnection { 1 };

enum class ReadOutcome { Found, NotThere, Busy, Failed };

// One try, on a connection made for it and gone before this returns.
ReadOutcome readSongOnce(const QString &databasePath, const QString &serverKey,
    const QString &songId, std::optional<LibraryTrack> *found)
{
    const QString name
        = QStringLiteral("linuxbee-remote-read-%1").arg(nextReadConnection.fetch_add(1));
    ReadOutcome outcome = ReadOutcome::Failed;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(databasePath);
        // Never makes the file. The driver waits for nothing (Qt's own is 5 s): the 2 s loop in
        // readCatalogueTrack is the wait (RM-PLAY, N-5b round 2).
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=0"));
        if (!db.open()) {
            outcome = isBusy(db.lastError()) ? ReadOutcome::Busy : ReadOutcome::Failed;
        } else {
            QSqlQuery query(db);
            if (!query.prepare(QStringLiteral("SELECT ") + songColumns
                    + QStringLiteral(" FROM songs WHERE id = ?"))) {
                outcome = isBusy(query.lastError()) ? ReadOutcome::Busy : ReadOutcome::Failed;
            } else {
                query.addBindValue(songId);
                if (!query.exec()) {
                    outcome = isBusy(query.lastError()) ? ReadOutcome::Busy : ReadOutcome::Failed;
                } else if (query.next()) {
                    *found = trackFrom(query, serverKey);
                    outcome = ReadOutcome::Found;
                } else if (query.lastError().isValid()) { // the step failed, no row was missing
                    outcome = isBusy(query.lastError()) ? ReadOutcome::Busy : ReadOutcome::Failed;
                } else {
                    outcome = ReadOutcome::NotThere;
                }
            }
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(name);
    return outcome;
}

}

std::optional<LibraryTrack> readCatalogueTrack(
    const QString &databasePath, const QString &serverKey, const QString &songId)
{
    // The file is never made: a catalogue that is not there has no song.
    if (databasePath.isEmpty() || songId.isEmpty() || !QFileInfo::exists(databasePath))
        return std::nullopt;
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        std::optional<LibraryTrack> found;
        const ReadOutcome outcome = readSongOnce(databasePath, serverKey, songId, &found);
        if (outcome == ReadOutcome::Found)
            return found;
        if (outcome != ReadOutcome::Busy || clock.hasExpired(kReadWaitMs))
            return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); // a writer holds it: ask again
    }
}

QStringList Catalogue::playlistSongs(const QString &playlistId) const
{
    QStringList ids;
    if (!d->isOpen())
        return ids;
    QSqlError error;
    {
        QSqlQuery query(d->database());
        if (query.prepare(QStringLiteral(
                "SELECT songId FROM playlist_songs WHERE playlistId = ? ORDER BY position"))) {
            query.addBindValue(playlistId);
            if (query.exec()) {
                while (query.next())
                    ids.append(query.value(0).toString());
            }
        }
        error = query.lastError();
    }
    d->met(error);
    if (error.isValid())
        ids.clear();
    return ids;
}

QList<std::pair<QString, QString>> Catalogue::playlists() const
{
    // RM-NODES: id and name, by name with the case aside, then by id.
    QList<std::pair<QString, QString>> found;
    if (!d->isOpen())
        return found;
    QSqlError error;
    {
        QSqlQuery query(d->database());
        if (query.exec(QStringLiteral("SELECT id, name FROM playlists"))) {
            while (query.next())
                found.append({ query.value(0).toString(), query.value(1).toString() });
        }
        error = query.lastError();
    }
    d->met(error);
    if (error.isValid())
        found.clear();
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
        const QString left = a.second.toCaseFolded();
        const QString right = b.second.toCaseFolded();
        if (left != right)
            return left < right;
        return a.first < b.first;
    });
    return found;
}

// ---------------------------------------------------------------------------------------------
// The sync

struct Sync::Private {
    Sync *owner = nullptr;
    Server server;
    Catalogue *catalogue = nullptr;
    int timeoutMs = 10000;
    bool refusedKey = false;
    bool running = false;
    bool noAnswer = false; // RM-REACH: the request on its way, or the last one, got no answer

    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    bool timedOut = false; // RM-TIMEOUT: the whole answer's time ran out
    bool tooBig = false; // RM-SIZE: the answer passed the cap
    bool overBudget = false; // RM-BUDGET: the pass's answers passed their share of bytes
    bool shortPageSeen = false; // RM-SYNC (N-1L): a short song page did not end the songs

    Catalogue::Private::Everything read;
    QSet<QString> seenSongs, seenAlbums; // RM-SYNC: what this pass has read
    // RM-BUDGET: what this pass has read so far; none of it comes from the server.
    qint64 bytes = 0;
    qint64 entries = 0;
    qint64 requests = 0;
    struct Scan {
        bool known = false;
        bool scanning = false;
        QString lastScan;
        qint64 count = 0;
    };
    Scan firstScan; // RM-SCAN
    QList<QString> playlistIds; // the playlists to read one by one
    qsizetype nextPlaylist = 0;
    QHash<QString, int> playlistCounts; // RM-LISTS (round 3): getPlaylists' songCount, by id

    static constexpr int songPage = 1000;
    static constexpr int albumPage = 500;
    static constexpr qint64 sizeCap = qint64(16) * 1024 * 1024; // RM-SIZE
    // RM-BUDGET
    static constexpr qint64 budgetBytes = qint64(128) * 1024 * 1024;
    static constexpr qint64 budgetEntries = 200000;
    static constexpr qint64 budgetRequests = 2000;
    static constexpr qint64 staleSlack = 1000; // songs read may pass `count` by one page

    // Words the report gives.
    static QString budgetWords()
    {
        return QStringLiteral("Navidrome's answers passed what one sync reads (128 MiB, 200,000 "
                              "entries or 2,000 requests); nothing was stored.");
    }
    static QString staleWords()
    {
        return QStringLiteral("Navidrome sent more songs than its scan status counts; nothing was "
                              "stored. Run a full scan in Navidrome, then sync again.");
    }
    static QString refusedWords() { return QStringLiteral("Navidrome refused the key."); }
    static QString silentWords() { return QStringLiteral("Navidrome did not answer."); }
    static QString unreadableWords()
    {
        return QStringLiteral("Navidrome gave an answer linuxBee could not read.");
    }
    static QString cutWords() { return QStringLiteral("Navidrome's answer was cut short."); }

    // Whether the address may be reached at all: RM-ONLY, then RM-HTTP. Empty when it may.
    QString addressProblem() const;
    QUrl requestUrl(const QString &endpoint) const;
    QByteArray formBody(const QList<std::pair<QString, QString>> &params) const;
    // `object` is the key an ok answer of this endpoint holds; an ok answer without it is
    // unreadable.
    void ask(const QString &endpoint, const QList<std::pair<QString, QString>> &params,
        const QString &object, std::function<void(const QJsonObject &)> then);
    void scan(bool first);
    void end(const QString &refused, bool notStored = false);
    void endQueued(const QString &refused);
    void songs(int offset);
    void albums(int offset);
    void playlists();
    void playlist();
    void finish();

    // Round 4: false when a field read is of another type than its own (the pass then stops).
    static bool readSong(const QJsonObject &o, Catalogue::Private::Song *s);
    // Round 3: the list at `key` of `o`; absent is an empty list, present and not a list is false.
    static bool listOf(const QJsonObject &o, const QString &key, QJsonArray *list);
    // Round 4: the typed readers. Absent leaves the field empty; present and another type is false.
    static bool idOf(const QJsonValue &value, QString *id);
    static bool optionalId(const QJsonObject &o, const QString &key, QString *id);
    static bool textField(const QJsonObject &o, const QString &key, QString *text);
    static bool numberField(const QJsonObject &o, const QString &key, double *number);
    static bool wholeNumber(const QJsonValue &value, qint64 *whole);
    // RM-BUDGET: counts `n` more entries; false when the pass has read more than it may.
    bool countEntries(qsizetype n)
    {
        entries += n;
        return entries <= budgetEntries;
    }
};

bool Sync::Private::idOf(const QJsonValue &value, QString *id)
{
    if (value.isString()) {
        *id = value.toString();
        return !id->isEmpty();
    }
    qint64 whole = 0;
    if (!wholeNumber(value, &whole))
        return false;
    *id = QString::number(whole);
    return true;
}

bool Sync::Private::wholeNumber(const QJsonValue &value, qint64 *whole)
{
    if (!value.isDouble())
        return false;
    const double d = value.toDouble();
    // A number JSON can hold exactly, with no fraction.
    if (!(d >= -9007199254740992.0 && d <= 9007199254740992.0) || d != std::floor(d))
        return false;
    *whole = qint64(d);
    return true;
}

bool Sync::Private::optionalId(const QJsonObject &o, const QString &key, QString *id)
{
    const QJsonValue value = o.value(key);
    if (value.isUndefined()) {
        id->clear();
        return true;
    }
    if (value.isString()) {
        *id = value.toString();
        return true;
    }
    qint64 whole = 0;
    if (!wholeNumber(value, &whole))
        return false;
    *id = QString::number(whole);
    return true;
}

bool Sync::Private::textField(const QJsonObject &o, const QString &key, QString *text)
{
    const QJsonValue value = o.value(key);
    if (value.isUndefined()) {
        text->clear();
        return true;
    }
    if (!value.isString())
        return false;
    *text = value.toString();
    return true;
}

bool Sync::Private::numberField(const QJsonObject &o, const QString &key, double *number)
{
    const QJsonValue value = o.value(key);
    if (value.isUndefined()) {
        *number = 0;
        return true;
    }
    if (!value.isDouble())
        return false;
    *number = value.toDouble();
    return true;
}

bool Sync::Private::listOf(const QJsonObject &o, const QString &key, QJsonArray *list)
{
    const QJsonValue value = o.value(key);
    if (value.isUndefined())
        return true;
    if (!value.isArray())
        return false;
    *list = value.toArray();
    return true;
}

QString Sync::Private::addressProblem() const
{
    return detail::addressProblem(server.address);
}

QUrl Sync::Private::requestUrl(const QString &endpoint) const
{
    return detail::requestUrl(server.address, endpoint);
}

QByteArray Sync::Private::formBody(const QList<std::pair<QString, QString>> &params) const
{
    return detail::formBody(server.apiKey, params);
}

void Sync::Private::end(const QString &refused, bool notStored)
{
    running = false;
    read = { };
    playlistIds.clear();
    SyncReport report;
    report.refused = refused;
    report.noAnswer = noAnswer;
    report.notStored = notStored;
    // A catalogue destroyed during the pass is not asked (it lists itself only while it lives).
    // One that is held is not asked either: each read would wait again.
    if (!notStored && catalogue && privateOf(catalogue)) {
        report.songs = catalogue->songCount();
        if (catalogue->trouble() == Catalogue::Trouble::None)
            report.albums = catalogue->albumCount();
        if (catalogue->trouble() == Catalogue::Trouble::None)
            report.playlists = catalogue->playlistCount();
    }
    emit owner->finished(report);
}

void Sync::Private::endQueued(const QString &refused)
{
    QPointer<Sync> guard(owner);
    QMetaObject::invokeMethod(
        owner,
        [this, guard, refused] {
            if (guard)
                end(refused);
        },
        Qt::QueuedConnection);
}

void Sync::Private::ask(const QString &endpoint, const QList<std::pair<QString, QString>> &params,
    const QString &object, std::function<void(const QJsonObject &)> then)
{
    // RM-BUDGET: the 2,001st request of a pass is not made.
    if (++requests > budgetRequests)
        return end(budgetWords());
    const QNetworkRequest request = detail::buildRequest(server.address, endpoint, timeoutMs);
    timedOut = false;
    tooBig = false;
    overBudget = false;
    noAnswer = false;
    // RM-REACH: that Navidrome answered the last request, as a property of the Sync.
    owner->setProperty("answered", false);
    QNetworkReply *r = network.post(request, formBody(params));
    reply = r;
    // RM-TIMEOUT: one shot for the whole answer, however the bytes come.
    auto *whole = new QTimer(r);
    whole->setSingleShot(true);
    QObject::connect(whole, &QTimer::timeout, r, [this, r] {
        timedOut = true;
        r->abort();
    });
    whole->start(timeoutMs);
    // RM-SIZE: an answer past the cap, stated or received, is not read on.
    QObject::connect(r, &QNetworkReply::downloadProgress, r, [this, r](qint64 got, qint64 total) {
        if (got > sizeCap || total > sizeCap) {
            tooBig = true;
            r->abort();
        }
        // RM-BUDGET: the pass's answers together, this one still arriving.
        if (bytes + got > budgetBytes || (total > 0 && bytes + total > budgetBytes)) {
            overBudget = true;
            r->abort();
        }
    });
    QObject::connect(r, &QNetworkReply::finished, owner, [this, r, then, object] {
        r->deleteLater();
        if (reply == r)
            reply.clear();
        if (!running)
            return;
        if (overBudget)
            return end(budgetWords());
        if (tooBig)
            return end(unreadableWords());
        if (timedOut) {
            noAnswer = true;
            return end(silentWords());
        }
        const QNetworkReply::NetworkError failure = r->error();
        const QByteArray body = r->readAll();
        bytes += body.size();
        if (bytes > budgetBytes)
            return end(budgetWords());
        // The server's own words come first: an error answer is JSON with a code.
        QJsonParseError parsed;
        const QJsonDocument document = QJsonDocument::fromJson(body, &parsed);
        const QJsonObject top
            = document.object().value(QStringLiteral("subsonic-response")).toObject();
        const bool navidrome = parsed.error == QJsonParseError::NoError && !top.isEmpty();
        owner->setProperty("answered", navidrome);
        // RM-REACH: no connection, nothing in time, or a gateway's 502 to 504. Never read from
        // the words below.
        if (!navidrome) {
            const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            noAnswer = status == 0 || (status >= 502 && status <= 504)
                || failure == QNetworkReply::TimeoutError
                || failure == QNetworkReply::OperationCanceledError;
        }
        if (navidrome) {
            if (top.value(QStringLiteral("status")).toString() == QLatin1String("ok")
                && failure == QNetworkReply::NoError) {
                // An ok answer without its object is not an empty library.
                // Round 3: nor is an object that is not an object.
                if (!top.value(object).isObject())
                    return end(unreadableWords());
                return then(top);
            }
            if (top.value(QStringLiteral("status")).toString() == QLatin1String("failed")) {
                const int code = top.value(QStringLiteral("error"))
                                     .toObject()
                                     .value(QStringLiteral("code"))
                                     .toInt();
                // RM-AUTH: 40 to 44 are a key, or a way of signing in, that is not taken; it is
                // never tried again.
                if (code >= 40 && code <= 44) {
                    refusedKey = true;
                    return end(refusedWords());
                }
                return end(QStringLiteral("Navidrome answered with error %1.").arg(code));
            }
        }
        if (failure == QNetworkReply::TimeoutError
            || failure == QNetworkReply::OperationCanceledError)
            return end(silentWords()); // RM-TIMEOUT
        if (failure != QNetworkReply::NoError) {
            const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 200 && status < 300)
                return end(cutWords()); // a good status, then the transport failed
            if (status > 0)
                return end(QStringLiteral("Navidrome answered with HTTP %1.").arg(status));
            return end(QStringLiteral("The connection to Navidrome was lost."));
        }
        end(unreadableWords());
    });
}

void Sync::Private::scan(bool first)
{
    ask(QStringLiteral("getScanStatus"), { }, QStringLiteral("scanStatus"),
        [this, first](const QJsonObject &top) {
            const QJsonObject o = top.value(QStringLiteral("scanStatus")).toObject();
            Scan now;
            now.known = true;
            // Round 4: `scanning` is a bool and `count` a whole number of at least 0, both
            // required; `lastScan` is a string, or absent.
            const QJsonValue scanning = o.value(QStringLiteral("scanning"));
            if (!scanning.isBool())
                return end(unreadableWords());
            now.scanning = scanning.toBool();
            if (!wholeNumber(o.value(QStringLiteral("count")), &now.count) || now.count < 0)
                return end(unreadableWords());
            if (!textField(o, QStringLiteral("lastScan"), &now.lastScan))
                return end(unreadableWords());
            // RM-SCAN: a library being scanned, or changed between the two readings, is not read.
            if (now.scanning)
                return end(QStringLiteral("Navidrome is scanning its library; nothing was stored. "
                                          "Try again when it is done."));
            if (first) {
                firstScan = now;
                return songs(0);
            }
            if (now.lastScan != firstScan.lastScan || now.count != firstScan.count)
                return end(QStringLiteral("Navidrome's library changed while linuxBee read it; "
                                          "nothing was stored."));
            finish();
        });
}

bool Sync::Private::readSong(const QJsonObject &o, Catalogue::Private::Song *s)
{
    // Round 4: every field read is absent or of its own type; the id is a non-empty string or a
    // whole number.
    if (!idOf(o.value(QStringLiteral("id")), &s->id))
        return false;
    QString displayArtist, plainArtist;
    if (!textField(o, QStringLiteral("title"), &s->title)
        || !textField(o, QStringLiteral("artist"), &s->artist)
        || !textField(o, QStringLiteral("album"), &s->album)
        || !optionalId(o, QStringLiteral("albumId"), &s->albumId)
        || !textField(o, QStringLiteral("displayAlbumArtist"), &displayArtist)
        || !textField(o, QStringLiteral("albumArtist"), &plainArtist)
        || !textField(o, QStringLiteral("genre"), &s->genre)
        || !textField(o, QStringLiteral("suffix"), &s->suffix)
        || !textField(o, QStringLiteral("musicBrainzId"), &s->mbid))
        return false;
    // Album Artist: the server's display name, else the album artists joined as the server joins
    // them.
    s->albumArtist = displayArtist;
    if (s->albumArtist.isEmpty())
        s->albumArtist = plainArtist;
    QStringList names;
    const QJsonValue artists = o.value(QStringLiteral("albumArtists"));
    if (!artists.isUndefined()) {
        if (!artists.isArray())
            return false;
        for (const QJsonValue &a : artists.toArray()) {
            if (!a.isObject())
                return false;
            QString name;
            if (!textField(a.toObject(), QStringLiteral("name"), &name))
                return false;
            names.append(name);
        }
    }
    if (s->albumArtist.isEmpty())
        s->albumArtist = names.join(QStringLiteral(u" \u2022 "));
    double track = 0, disc = 0, year = 0, duration = 0, bitRate = 0, samplingRate = 0,
           channelCount = 0, rating = 0, playCount = 0, size = 0;
    if (!numberField(o, QStringLiteral("track"), &track)
        || !numberField(o, QStringLiteral("discNumber"), &disc)
        || !numberField(o, QStringLiteral("year"), &year)
        || !numberField(o, QStringLiteral("duration"), &duration)
        || !numberField(o, QStringLiteral("bitRate"), &bitRate)
        || !numberField(o, QStringLiteral("samplingRate"), &samplingRate)
        || !numberField(o, QStringLiteral("channelCount"), &channelCount)
        || !numberField(o, QStringLiteral("userRating"), &rating)
        || !numberField(o, QStringLiteral("playCount"), &playCount)
        || !numberField(o, QStringLiteral("size"), &size))
        return false;
    s->track = intOf(track);
    s->disc = intOf(disc);
    s->year = intOf(year);
    s->duration = intOf(duration);
    s->bitRate = intOf(bitRate);
    s->samplingRate = intOf(samplingRate);
    s->channelCount = intOf(channelCount);
    s->rating = intOf(rating);
    s->playCount = intOf(playCount);
    s->size = sizeOf(size);
    // `starred` is the date it was starred (a string), or a bool; absent when it was not.
    const QJsonValue starred = o.value(QStringLiteral("starred"));
    if (!starred.isUndefined() && !starred.isBool() && !starred.isString())
        return false;
    s->starred = starred.isBool() ? starred.toBool() : !starred.toString().isEmpty();
    return true;
}

void Sync::Private::songs(int offset)
{
    ask(QStringLiteral("search3"),
        { { QStringLiteral("query"), QString() },
            { QStringLiteral("artistCount"), QStringLiteral("0") },
            { QStringLiteral("albumCount"), QStringLiteral("0") },
            { QStringLiteral("songCount"), QString::number(songPage) },
            { QStringLiteral("songOffset"), QString::number(offset) } },
        QStringLiteral("searchResult3"), [this, offset](const QJsonObject &top) {
            // An empty page has no `song` array: that is no songs, not an error.
            QJsonArray page;
            if (!listOf(top.value(QStringLiteral("searchResult3")).toObject(),
                    QStringLiteral("song"), &page))
                return end(unreadableWords());
            // RM-BUDGET: counted before the entries are read.
            if (!countEntries(page.size()))
                return end(budgetWords());
            bool news = false;
            for (const QJsonValue &value : page) {
                // Round 4: an entry is an object, each field of its own type, its id non-empty.
                Catalogue::Private::Song song;
                if (!value.isObject() || !readSong(value.toObject(), &song))
                    return end(unreadableWords());
                if (!seenSongs.contains(song.id)) {
                    seenSongs.insert(song.id);
                    news = true;
                }
                read.songs.append(song);
            }
            // Round 4: no more songs than getScanStatus counted plus one page, after every page,
            // a short one too.
            if (qint64(read.songs.size()) > firstScan.count + staleSlack)
                return end(staleWords());
            // An empty page ends the songs.
            if (page.isEmpty())
                return albums(0);
            // Any page that is not empty and holds nothing new: the server is not paging.
            if (!news)
                return end(unreadableWords());
            // A short page ends them only once the songs read reach the count; otherwise the next
            // page is asked for at the offset reached.
            // (N-1L) Once a short page has not ended them, only an empty page does.
            if (page.size() < songPage && !shortPageSeen) {
                if (qint64(seenSongs.size()) >= firstScan.count)
                    return albums(0);
                shortPageSeen = true;
            }
            songs(offset + int(page.size()));
        });
}

void Sync::Private::albums(int offset)
{
    ask(QStringLiteral("getAlbumList2"),
        { { QStringLiteral("type"), QStringLiteral("alphabeticalByName") },
            { QStringLiteral("size"), QString::number(albumPage) },
            { QStringLiteral("offset"), QString::number(offset) } },
        QStringLiteral("albumList2"), [this, offset](const QJsonObject &top) {
            QJsonArray page;
            if (!listOf(top.value(QStringLiteral("albumList2")).toObject(), QStringLiteral("album"),
                    &page))
                return end(unreadableWords());
            if (!countEntries(page.size()))
                return end(budgetWords());
            bool news = false;
            for (const QJsonValue &value : page) {
                // Round 4: an entry is an object; its id is non-empty, its fields of their types.
                if (!value.isObject())
                    return end(unreadableWords());
                const QJsonObject o = value.toObject();
                Catalogue::Private::Album album;
                double year = 0, songCount = 0;
                if (!idOf(o.value(QStringLiteral("id")), &album.id)
                    || !textField(o, QStringLiteral("name"), &album.name)
                    || !textField(o, QStringLiteral("artist"), &album.artist)
                    || !numberField(o, QStringLiteral("year"), &year)
                    || !numberField(o, QStringLiteral("songCount"), &songCount))
                    return end(unreadableWords());
                album.year = intOf(year);
                album.songCount = intOf(songCount);
                if (!seenAlbums.contains(album.id)) {
                    seenAlbums.insert(album.id);
                    news = true;
                }
                read.albums.append(album);
            }
            // Round 4: no more albums than the songs read plus one page, after every page, a short
            // one too.
            if (read.albums.size() > read.songs.size() + albumPage)
                return end(unreadableWords());
            // Only an empty page ends the albums.
            if (page.isEmpty())
                return playlists();
            if (!news)
                return end(unreadableWords());
            albums(offset + int(page.size()));
        });
}

void Sync::Private::playlists()
{
    ask(QStringLiteral("getPlaylists"), { }, QStringLiteral("playlists"),
        [this](const QJsonObject &top) {
            playlistIds.clear();
            nextPlaylist = 0;
            playlistCounts.clear();
            QJsonArray lists;
            if (!listOf(top.value(QStringLiteral("playlists")).toObject(),
                    QStringLiteral("playlist"), &lists))
                return end(unreadableWords());
            if (!countEntries(lists.size()))
                return end(budgetWords());
            for (const QJsonValue &value : std::as_const(lists)) {
                // Round 4: a playlist listed with no readable id stops the pass: skipped, it would
                // be removed.
                QString id;
                if (!value.isObject() || !idOf(value.toObject().value(QStringLiteral("id")), &id))
                    return end(unreadableWords());
                playlistIds.append(id);
                playlistCounts.insert(
                    id, value.toObject().value(QStringLiteral("songCount")).toInt(-1));
            }
            playlist();
        });
}

void Sync::Private::playlist()
{
    if (nextPlaylist >= playlistIds.size())
        return scan(false); // RM-SCAN: the second reading, after the last playlist
    const QString id = playlistIds.at(nextPlaylist);
    ask(QStringLiteral("getPlaylist"), { { QStringLiteral("id"), id } }, QStringLiteral("playlist"),
        [this, id](const QJsonObject &top) {
            const QJsonObject o = top.value(QStringLiteral("playlist")).toObject();
            Catalogue::Private::Playlist list;
            // Round 4: the answer is the playlist asked for; another id would replace it, none
            // would remove it.
            if (!idOf(o.value(QStringLiteral("id")), &list.id) || list.id != id)
                return end(unreadableWords());
            if (!textField(o, QStringLiteral("name"), &list.name)
                || !textField(o, QStringLiteral("owner"), &list.owner)
                || !textField(o, QStringLiteral("changed"), &list.changed))
                return end(unreadableWords());
            const QJsonValue readonly = o.value(QStringLiteral("readonly"));
            if (!readonly.isUndefined() && !readonly.isBool())
                return end(unreadableWords());
            list.readonly = readonly.toBool();
            // A playlist with no songs has no `entry` list. A song twice is kept twice. `entry`
            // is absent, or a list of objects each with an id.
            QJsonArray entries;
            if (!listOf(o, QStringLiteral("entry"), &entries))
                return end(unreadableWords());
            if (!countEntries(entries.size()))
                return end(budgetWords());
            for (const QJsonValue &entry : std::as_const(entries)) {
                QString songId;
                if (!entry.isObject()
                    || !idOf(entry.toObject().value(QStringLiteral("id")), &songId))
                    return end(unreadableWords());
                list.songs.append(songId);
            }
            list.partial = playlistCounts.value(id, -1) > list.songs.size();
            read.playlists.append(list);
            ++nextPlaylist;
            playlist();
        });
}

void Sync::Private::finish()
{
    // RM-SYNC: everything was read; now it is stored in one transaction, and only now is anything
    // removed.
    QString error;
    int removed = 0;
    int playlistsRemoved = 0;
    // Round 4: fewer distinct songs read than the server counts: what was read is written, and
    // nothing is removed.
    const bool hold = qint64(seenSongs.size()) < firstScan.count;
    Catalogue::Private *held = privateOf(catalogue);
    if (!held
        || !held->store(read, detail::serverAddressKey(server.address), hold, &removed,
            &playlistsRemoved, &error))
        return end(error.isEmpty() ? QStringLiteral("The catalogue is not open.") : error,
            held && held->trouble == Catalogue::Trouble::Held);
    running = false;
    SyncReport report;
    report.completed = true;
    // Stored. A count that cannot be read just now is what was read, never "none".
    auto counted = [this](int found, qsizetype readNow) {
        return catalogue->trouble() == Catalogue::Trouble::None ? found : int(readNow);
    };
    report.songs = counted(catalogue->songCount(), seenSongs.size());
    report.albums = counted(catalogue->albumCount(), seenAlbums.size());
    report.playlists = counted(catalogue->playlistCount(), read.playlists.size());
    report.removed = removed;
    report.playlistsRemoved = playlistsRemoved;
    report.removalsHeld = hold;
    read = { };
    playlistIds.clear();
    emit owner->finished(report);
}

Sync::Sync(const Server &server, Catalogue *catalogue, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->server = server;
    d->catalogue = catalogue;
    // Whatever the system says, nothing goes through a proxy: the key is in the query.
    d->network.setProxy(QNetworkProxy::NoProxy);
}

Sync::~Sync()
{
    d->running = false;
    if (d->reply) {
        d->reply->disconnect();
        d->reply->abort();
    }
}

void Sync::setTimeoutMs(int ms)
{
    if (ms > 0)
        d->timeoutMs = ms;
}

void Sync::start()
{
    if (d->running)
        return;
    d->running = true;
    d->read = { };
    d->seenSongs.clear();
    d->seenAlbums.clear();
    d->shortPageSeen = false;
    d->bytes = 0;
    d->entries = 0;
    d->requests = 0;
    d->noAnswer = false;
    setProperty("answered", false);
    d->firstScan = { };
    // RM-AUTH: a refused key is never asked again.
    if (d->refusedKey)
        return d->endQueued(Private::refusedWords());
    // RM-ONLY and RM-HTTP: judged before any connection.
    const QString problem = d->addressProblem();
    if (!problem.isEmpty())
        return d->endQueued(problem);
    if (!d->catalogue)
        return d->endQueued(QStringLiteral("The catalogue is not open."));
    // The first request is made from the event loop, so that finished() never comes from in here.
    QPointer<Sync> guard(this);
    QMetaObject::invokeMethod(
        this,
        [this, guard] {
            if (guard && d->running)
                d->scan(true); // RM-SCAN: the first reading, before the first page
        },
        Qt::QueuedConnection);
}

bool Sync::refusedByServer() const
{
    return d->refusedKey;
}

}
