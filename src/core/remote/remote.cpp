#include "remote/remote.h"

#include <QDir>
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

#include <atomic>
#include <functional>
#include <mutex>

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

// A string of the JSON value whatever its type (an id may come as a number).
QString textOf(const QJsonValue &value)
{
    if (value.isString())
        return value.toString();
    if (value.isDouble())
        return QString::number(value.toVariant().toLongLong());
    return { };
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
// The catalogue

struct Catalogue::Private {
    QString connection;
    QString serverKey;

    struct Song {
        QString id, title, artist, album, albumId, albumArtist, genre, suffix;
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
        QStringList songs;
    };
    struct Everything {
        QList<Song> songs;
        QList<Album> albums;
        QList<Playlist> playlists;
    };

    QSqlDatabase database() const { return QSqlDatabase::database(connection, false); }
    bool isOpen() const { return !connection.isEmpty() && database().isOpen(); }
    int count(const QString &table) const;
    void close();
    // RM-SYNC: one transaction; nothing stored on any failure. `removed` counts songs.
    bool store(const Everything &all, int *removed, QString *error);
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

// The songs in one statement's order of columns.
const QString songColumns = QStringLiteral(
    "id, title, artist, album, albumId, albumArtist, genre, suffix, track, disc, year, duration, "
    "bitRate, samplingRate, channelCount, rating, playCount, starred, size");

}

int Catalogue::Private::count(const QString &table) const
{
    if (!isOpen())
        return 0;
    QSqlQuery query(database());
    if (!query.exec(QStringLiteral("SELECT COUNT(*) FROM ") + table) || !query.next())
        return 0;
    return query.value(0).toInt();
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

bool Catalogue::Private::store(const Everything &all, int *removed, QString *error)
{
    auto fail = [&](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    if (!isOpen())
        return fail(QStringLiteral("The catalogue is not open."));
    QSqlDatabase db = database();
    if (!db.transaction())
        return fail(QStringLiteral("The catalogue could not be written: ") + db.lastError().text());
    auto undo = [&](const QString &words) {
        db.rollback();
        return fail(words);
    };
    auto broke = [&](const QSqlQuery &query) {
        return undo(
            QStringLiteral("The catalogue could not be written: ") + query.lastError().text());
    };

    // The songs: what was there, then each song as read, then the ones not seen again.
    QSet<QString> before;
    {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("SELECT id FROM songs")))
            return broke(query);
        while (query.next())
            before.insert(query.value(0).toString());
    }
    QSet<QString> seen;
    {
        QSqlQuery query(db);
        if (!query.prepare(QStringLiteral("INSERT OR REPLACE INTO songs (") + songColumns
                + QStringLiteral(") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)")))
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
            if (!query.exec())
                return broke(query);
        }
    }
    int gone = 0;
    {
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

    // The albums and the playlists are the server's whole answer: what is stored is what was read.
    {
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
        if (!list.prepare(QStringLiteral("INSERT OR REPLACE INTO playlists (id, name, owner, "
                                         "changed, readonly) VALUES (?,?,?,?,?)"))
            || !entry.prepare(QStringLiteral(
                "INSERT INTO playlist_songs (playlistId, position, songId) VALUES (?,?,?)")))
            return broke(list.lastError().isValid() ? list : entry);
        for (const Playlist &p : all.playlists) {
            list.addBindValue(p.id);
            list.addBindValue(p.name);
            list.addBindValue(p.owner);
            list.addBindValue(p.changed);
            list.addBindValue(p.readonly ? 1 : 0);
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
    if (!db.commit())
        return undo(QStringLiteral("The catalogue could not be written: ") + db.lastError().text());
    if (removed)
        *removed = gone;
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
    auto fail = [&](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    d->close();
    if (databasePath.isEmpty())
        return fail(QStringLiteral("The catalogue has no file."));
    // The catalogue's own folder is made when it is missing.
    // RM-STORE: a folder made here is the owner's alone (0700); one that was there is left as it
    // is.
    const QString folder = QFileInfo(databasePath).absolutePath();
    QStringList madeHere;
    for (QString up = folder; !QFileInfo::exists(up); up = QFileInfo(up).absolutePath())
        madeHere.prepend(up);
    if (!QDir().mkpath(folder))
        return fail(QStringLiteral("The folder of the catalogue could not be made: ") + folder);
    for (const QString &made : std::as_const(madeHere))
        QFile::setPermissions(
            made, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    // The file is made private before SQLite writes into it, and kept so.
    const QFileDevice::Permissions ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    if (!QFileInfo::exists(databasePath)) {
        QFile created(databasePath);
        if (created.open(QIODevice::WriteOnly))
            created.close();
    }
    QFile::setPermissions(databasePath, ownerOnly);

    // A name of its own, so that the catalogue never meets the library's connection.
    const QString name
        = QStringLiteral("linuxbee-remote-catalogue-%1").arg(nextConnection.fetch_add(1));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(databasePath);
        if (!db.open()) {
            const QString words = db.lastError().text();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(name);
            return fail(QStringLiteral("The catalogue could not be opened: ") + words);
        }
        const QStringList tables {
            QStringLiteral("PRAGMA user_version = 1"),
            QStringLiteral(
                "CREATE TABLE IF NOT EXISTS songs (id TEXT PRIMARY KEY, title TEXT, artist TEXT, "
                "album TEXT, albumId TEXT, albumArtist TEXT, genre TEXT, suffix TEXT, track "
                "INTEGER, "
                "disc INTEGER, year INTEGER, duration INTEGER, bitRate INTEGER, samplingRate "
                "INTEGER, "
                "channelCount INTEGER, rating INTEGER, playCount INTEGER, starred INTEGER, size "
                "INTEGER)"),
            QStringLiteral(
                "CREATE TABLE IF NOT EXISTS albums (id TEXT PRIMARY KEY, name TEXT, artist TEXT, "
                "year INTEGER, songCount INTEGER)"),
            QStringLiteral(
                "CREATE TABLE IF NOT EXISTS playlists (id TEXT PRIMARY KEY, name TEXT, owner TEXT, "
                "changed TEXT, readonly INTEGER)"),
            QStringLiteral(
                "CREATE TABLE IF NOT EXISTS playlist_songs (playlistId TEXT, position INTEGER, "
                "songId TEXT, PRIMARY KEY (playlistId, position))"),
        };
        for (const QString &sql : tables) {
            QSqlQuery query(db);
            if (!query.exec(sql)) {
                const QString words = query.lastError().text();
                db.close();
                db = QSqlDatabase();
                QSqlDatabase::removeDatabase(name);
                return fail(QStringLiteral("The catalogue could not be made: ") + words);
            }
        }
    }
    QFile::setPermissions(databasePath, ownerOnly);
    d->connection = name;
    d->serverKey = serverKey;
    return true;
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
    QSqlQuery query(d->database());
    if (!query.exec(
            QStringLiteral("SELECT ") + songColumns + QStringLiteral(" FROM songs ORDER BY rowid")))
        return all;
    while (query.next())
        all.append(trackFrom(query, d->serverKey));
    return all;
}

std::optional<LibraryTrack> Catalogue::track(const QString &songId) const
{
    if (!d->isOpen())
        return std::nullopt;
    QSqlQuery query(d->database());
    if (!query.prepare(
            QStringLiteral("SELECT ") + songColumns + QStringLiteral(" FROM songs WHERE id = ?")))
        return std::nullopt;
    query.addBindValue(songId);
    if (!query.exec() || !query.next())
        return std::nullopt;
    return trackFrom(query, d->serverKey);
}

QStringList Catalogue::playlistSongs(const QString &playlistId) const
{
    QStringList ids;
    if (!d->isOpen())
        return ids;
    QSqlQuery query(d->database());
    if (!query.prepare(QStringLiteral(
            "SELECT songId FROM playlist_songs WHERE playlistId = ? ORDER BY position")))
        return ids;
    query.addBindValue(playlistId);
    if (!query.exec())
        return ids;
    while (query.next())
        ids.append(query.value(0).toString());
    return ids;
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

    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    bool timedOut = false; // RM-TIMEOUT: the whole answer's time ran out
    bool tooBig = false; // RM-SIZE: the answer passed the cap

    Catalogue::Private::Everything read;
    QSet<QString> seenSongs, seenAlbums; // RM-SYNC: what this pass has read
    struct Scan {
        bool known = false;
        bool scanning = false;
        QString lastScan;
        int count = 0;
    };
    Scan firstScan; // RM-SCAN
    QList<QString> playlistIds; // the playlists to read one by one
    qsizetype nextPlaylist = 0;

    static constexpr int songPage = 1000;
    static constexpr int albumPage = 500;
    static constexpr qint64 sizeCap = qint64(64) * 1024 * 1024; // RM-SIZE

    // Words the report gives.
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
    void end(const QString &refused);
    void endQueued(const QString &refused);
    void songs(int offset);
    void albums(int offset);
    void playlists();
    void playlist();
    void finish();

    static void readSong(const QJsonObject &o, Catalogue::Private::Song *s);
    // Round 3: the list at `key` of `o`; absent is an empty list, present and not a list is false.
    static bool listOf(const QJsonObject &o, const QString &key, QJsonArray *list);
};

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
    const QString host = hostOf(server.address);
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
    const QString scheme = server.address.scheme().toLower();
    if (host.isEmpty() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
        return QStringLiteral("The address of Navidrome is not an http or https address.");
    if (!httpAllowed(server.address))
        return QStringLiteral(
            "Navidrome at %1 is reached over https only: plain http is for this computer "
            "and the tailnet.")
            .arg(host);
    return { };
}

QUrl Sync::Private::requestUrl(const QString &endpoint) const
{
    // RM-AUTH: no query at all; the parameters go in the form body.
    QUrl url = server.address;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    url.setPath(path + QStringLiteral("/rest/") + endpoint + QStringLiteral(".view"));
    url.setQuery(QString());
    return url;
}

QByteArray Sync::Private::formBody(const QList<std::pair<QString, QString>> &params) const
{
    // RM-AUTH: the API key and none of u, p, t, s.
    QList<std::pair<QString, QString>> all {
        { QStringLiteral("apiKey"), server.apiKey },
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

void Sync::Private::end(const QString &refused)
{
    running = false;
    read = { };
    playlistIds.clear();
    SyncReport report;
    report.refused = refused;
    // A catalogue destroyed during the pass is not asked (it lists itself only while it lives).
    if (catalogue && privateOf(catalogue)) {
        report.songs = catalogue->songCount();
        report.albums = catalogue->albumCount();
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
    QNetworkRequest request(requestUrl(endpoint));
    request.setHeader(QNetworkRequest::UserAgentHeader,
        QStringLiteral("linuxBee/") + QStringLiteral(LINUXBEE_VERSION));
    request.setHeader(
        QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    // The silence between two bytes is bounded here; the whole answer below (RM-TIMEOUT).
    request.setTransferTimeout(timeoutMs);
    // A redirect could lead to a host RM-ONLY and RM-HTTP did not judge: none is followed.
    request.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    timedOut = false;
    tooBig = false;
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
    });
    QObject::connect(r, &QNetworkReply::finished, owner, [this, r, then, object] {
        r->deleteLater();
        if (reply == r)
            reply.clear();
        if (!running)
            return;
        if (tooBig)
            return end(unreadableWords());
        if (timedOut)
            return end(silentWords());
        const QNetworkReply::NetworkError failure = r->error();
        const QByteArray body = r->readAll();
        // The server's own words come first: an error answer is JSON with a code.
        QJsonParseError parsed;
        const QJsonDocument document = QJsonDocument::fromJson(body, &parsed);
        const QJsonObject top
            = document.object().value(QStringLiteral("subsonic-response")).toObject();
        if (parsed.error == QJsonParseError::NoError && !top.isEmpty()) {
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
            now.scanning = o.value(QStringLiteral("scanning")).toBool();
            now.lastScan = o.value(QStringLiteral("lastScan")).toString();
            now.count = o.value(QStringLiteral("count")).toInt();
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

void Sync::Private::readSong(const QJsonObject &o, Catalogue::Private::Song *s)
{
    s->id = textOf(o.value(QStringLiteral("id")));
    s->title = o.value(QStringLiteral("title")).toString();
    s->artist = o.value(QStringLiteral("artist")).toString();
    s->album = o.value(QStringLiteral("album")).toString();
    s->albumId = textOf(o.value(QStringLiteral("albumId")));
    // Album Artist: the server's display name, else the album artists joined as the server joins
    // them.
    s->albumArtist = o.value(QStringLiteral("displayAlbumArtist")).toString();
    if (s->albumArtist.isEmpty())
        s->albumArtist = o.value(QStringLiteral("albumArtist")).toString();
    if (s->albumArtist.isEmpty()) {
        QStringList names;
        for (const QJsonValue &a : o.value(QStringLiteral("albumArtists")).toArray())
            names.append(a.toObject().value(QStringLiteral("name")).toString());
        s->albumArtist = names.join(QStringLiteral(u" \u2022 "));
    }
    s->genre = o.value(QStringLiteral("genre")).toString();
    s->suffix = o.value(QStringLiteral("suffix")).toString();
    s->track = o.value(QStringLiteral("track")).toInt();
    s->disc = o.value(QStringLiteral("discNumber")).toInt();
    s->year = o.value(QStringLiteral("year")).toInt();
    s->duration = o.value(QStringLiteral("duration")).toInt();
    s->bitRate = o.value(QStringLiteral("bitRate")).toInt();
    s->samplingRate = o.value(QStringLiteral("samplingRate")).toInt();
    s->channelCount = o.value(QStringLiteral("channelCount")).toInt();
    s->rating = o.value(QStringLiteral("userRating")).toInt();
    s->playCount = o.value(QStringLiteral("playCount")).toInt();
    // `starred` is the date it was starred; absent when it was not.
    const QJsonValue starred = o.value(QStringLiteral("starred"));
    s->starred = starred.isBool() ? starred.toBool() : !starred.toString().isEmpty();
    s->size = qint64(o.value(QStringLiteral("size")).toDouble());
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
            bool news = false;
            for (const QJsonValue &value : page) {
                Catalogue::Private::Song song;
                readSong(value.toObject(), &song);
                if (song.id.isEmpty()) // round 3: an entry with no id is unreadable
                    return end(unreadableWords());
                if (!seenSongs.contains(song.id)) {
                    seenSongs.insert(song.id);
                    news = true;
                }
                read.songs.append(song);
            }
            // Round 3: no more songs than getScanStatus counted, and one page.
            if (read.songs.size() > qsizetype(firstScan.count) + songPage)
                return end(unreadableWords());
            if (page.size() < songPage)
                return albums(0);
            // RM-SYNC: a full page with nothing new means the server is not paging.
            if (!news)
                return end(unreadableWords());
            songs(offset + songPage);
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
            bool news = false;
            for (const QJsonValue &value : page) {
                const QJsonObject o = value.toObject();
                Catalogue::Private::Album album;
                album.id = textOf(o.value(QStringLiteral("id")));
                album.name = o.value(QStringLiteral("name")).toString();
                album.artist = o.value(QStringLiteral("artist")).toString();
                album.year = o.value(QStringLiteral("year")).toInt();
                album.songCount = o.value(QStringLiteral("songCount")).toInt();
                if (album.id.isEmpty()) // round 3: an entry with no id is unreadable
                    return end(unreadableWords());
                if (!seenAlbums.contains(album.id)) {
                    seenAlbums.insert(album.id);
                    news = true;
                }
                read.albums.append(album);
            }
            // Round 3: no more albums than the songs read, and one page.
            if (read.albums.size() > read.songs.size() + albumPage)
                return end(unreadableWords());
            if (page.size() < albumPage)
                return playlists();
            if (!news)
                return end(unreadableWords());
            albums(offset + albumPage);
        });
}

void Sync::Private::playlists()
{
    ask(QStringLiteral("getPlaylists"), { }, QStringLiteral("playlists"),
        [this](const QJsonObject &top) {
            playlistIds.clear();
            nextPlaylist = 0;
            QJsonArray lists;
            if (!listOf(top.value(QStringLiteral("playlists")).toObject(),
                    QStringLiteral("playlist"), &lists))
                return end(unreadableWords());
            for (const QJsonValue &value : std::as_const(lists)) {
                const QString id = textOf(value.toObject().value(QStringLiteral("id")));
                if (id.isEmpty()) // round 3: an entry with no id is unreadable
                    return end(unreadableWords());
                playlistIds.append(id);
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
        [this](const QJsonObject &top) {
            const QJsonObject o = top.value(QStringLiteral("playlist")).toObject();
            Catalogue::Private::Playlist list;
            list.id = textOf(o.value(QStringLiteral("id")));
            list.name = o.value(QStringLiteral("name")).toString();
            list.owner = o.value(QStringLiteral("owner")).toString();
            list.changed = o.value(QStringLiteral("changed")).toString();
            list.readonly = o.value(QStringLiteral("readonly")).toBool();
            // A playlist with no songs has no `entry` array. A song twice is kept twice.
            for (const QJsonValue &entry : o.value(QStringLiteral("entry")).toArray())
                list.songs.append(textOf(entry.toObject().value(QStringLiteral("id"))));
            if (!list.id.isEmpty())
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
    Catalogue::Private *held = privateOf(catalogue);
    if (!held || !held->store(read, &removed, &error))
        return end(error.isEmpty() ? QStringLiteral("The catalogue is not open.") : error);
    running = false;
    SyncReport report;
    report.completed = true;
    report.songs = catalogue->songCount();
    report.albums = catalogue->albumCount();
    report.playlists = catalogue->playlistCount();
    report.removed = removed;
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
