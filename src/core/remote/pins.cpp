#include "remote/pins.h"

#include "remote/remote_p.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStorageInfo>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <memory>
#include <optional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// RM-PIN (docs/spec/remote.md). What is kept, in <remoteData>/<key>/remote.db beside the catalogue:
// kept_pins (the pins), kept_members (the songs each pin holds), kept_songs (one row for each song
// that has, or is to have, a copy) and kept_for (the server's address, for carrying). A copy's name
// is linuxBee's own, and nothing is written, renamed or removed in files/ but through `Folder`,
// which takes no other name and never goes through a files/ that is a link. Nothing here logs, and
// no error text of a reply is kept: it can carry the address (RM-SECRET).
//
// Threads: localCopy reads d->remoteData only, which is set once; everything else is the owner's.
namespace linuxbee::remote {

namespace {

constexpr qint64 kDefaultCap = qint64(20) * 1000 * 1000 * 1000;
constexpr qint64 kDefaultMargin = qint64(1000) * 1000 * 1000;
constexpr qint64 kAnswerCap = 64 * 1024; // the most read of an answer that is not audio
constexpr qint64 kReadHold = 1024 * 1024;
constexpr int kWriteBusyMs = 500; // on the window's thread: a short wait for another writer
constexpr int kReadBusyMs = 2000;

std::atomic<int> nextConnection { 0 };

bool safeKey(const QString &key)
{
    return !key.isEmpty() && key != QLatin1String(".") && key != QLatin1String("..")
        && !key.contains(QLatin1Char('/')) && !key.contains(QLatin1Char('\\'))
        && !key.contains(QChar(0));
}

const QStringList &suffixes()
{
    static const QStringList all { QStringLiteral("flac"), QStringLiteral("mp3"),
        QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("m4a"), QStringLiteral("aac"),
        QStringLiteral("wav"), QStringLiteral("aiff"), QStringLiteral("aif"), QStringLiteral("wma"),
        QStringLiteral("ape"), QStringLiteral("wv"), QStringLiteral("mpc") };
    return all;
}

// The end of a copy's name for the server's suffix: from the list, or none.
QString ownSuffix(const QString &suffix)
{
    const QString lower = suffix.toLower();
    return suffixes().contains(lower) ? QLatin1Char('.') + lower : QString();
}

// Whether a name is one this class makes: 32 hex digits, a listed suffix or none, and ".part" for a
// half copy. Asked again before every use, whatever the table says.
bool ownName(const QString &name)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{32}(\\.(")
        + suffixes().join(QLatin1Char('|')) + QStringLiteral("))?(\\.part)?\\z"));
    return pattern.match(name).hasMatch();
}

QString suffixOf(const QString &name)
{
    const qsizetype dot = name.indexOf(QLatin1Char('.'));
    return dot < 0 ? QString() : name.mid(dot);
}

QString newName(const QString &suffix)
{
    QRandomGenerator *random = QRandomGenerator::system();
    return QStringLiteral("%1%2")
               .arg(random->generate64(), 16, 16, QLatin1Char('0'))
               .arg(random->generate64(), 16, 16, QLatin1Char('0'))
        + suffix;
}

QString partOf(const QString &name)
{
    return name + QStringLiteral(".part");
}

// A files/ folder, held by a descriptor that was not reached through a link: what is done in it is
// done there, whatever becomes of the path meanwhile, and no entry that is a link is followed.
class Folder {
public:
    enum State { Ok, Missing, Link, Unusable };

    Folder(const QString &path, bool create)
    {
        const QByteArray name = QFile::encodeName(path);
        struct stat at { };
        if (::lstat(name.constData(), &at) != 0) {
            if (errno != ENOENT)
                return;
            if (!create) {
                m_state = Missing;
                return;
            }
            if (::mkdir(name.constData(), 0700) != 0 && errno != EEXIST)
                return;
            if (::lstat(name.constData(), &at) != 0)
                return;
        }
        if (S_ISLNK(at.st_mode)) {
            m_state = Link;
            return;
        }
        if (!S_ISDIR(at.st_mode))
            return;
        m_fd = ::open(name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (m_fd >= 0)
            m_state = Ok;
    }
    ~Folder()
    {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Folder(const Folder &) = delete;
    Folder &operator=(const Folder &) = delete;

    State state() const { return m_state; }
    bool ok() const { return m_state == Ok; }

    // A plain file, not a link, of this length.
    bool plain(const QString &name, qint64 size) const
    {
        struct stat at { };
        return ok() && ownName(name)
            && ::fstatat(m_fd, QFile::encodeName(name).constData(), &at, AT_SYMLINK_NOFOLLOW) == 0
            && S_ISREG(at.st_mode) && qint64(at.st_size) == size;
    }
    // Removes the entry, a link as a link. True when no entry of ours is left at the name (a name
    // that is not ours is not touched).
    bool remove(const QString &name) const
    {
        if (!ownName(name))
            return true;
        return ok()
            && (::unlinkat(m_fd, QFile::encodeName(name).constData(), 0) == 0 || errno == ENOENT);
    }
    // A new file; -1 when anything is at the name.
    int createNew(const QString &name) const
    {
        if (!ok() || !ownName(name))
            return -1;
        return ::openat(m_fd, QFile::encodeName(name).constData(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    }
    // rename(2) into `to`. True too when there is nothing at `from` (it was moved before).
    bool move(const QString &from, const Folder &to, const QString &as) const
    {
        if (!ok() || !to.ok() || !ownName(from) || !ownName(as))
            return false;
        return ::renameat(m_fd, QFile::encodeName(from).constData(), to.m_fd,
                   QFile::encodeName(as).constData())
            == 0
            || errno == ENOENT;
    }
    bool rename(const QString &from, const QString &to) const
    {
        return ok() && ownName(from) && ownName(to)
            && ::renameat(m_fd, QFile::encodeName(from).constData(), m_fd,
                   QFile::encodeName(to).constData())
            == 0;
    }
    bool sameAs(const Folder &other) const
    {
        struct stat a { };
        struct stat b { };
        return ok() && other.ok() && ::fstat(m_fd, &a) == 0 && ::fstat(other.m_fd, &b) == 0
            && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    }

private:
    State m_state = Unusable;
    int m_fd = -1;
};

// A connection to one remote.db for the length of one call.
class Db {
public:
    enum Mode { Read, Write, Create };
    Db(const QString &path, Mode mode)
        : m_name(QStringLiteral("linuxbee-remote-pins-%1").arg(nextConnection.fetch_add(1)))
    {
        if (!QFileInfo::exists(path)) {
            if (mode != Create)
                return;
            // as the queue makes it: the folder and the file are the owner's alone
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
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name);
        db.setDatabaseName(path);
        db.setConnectOptions(mode == Read
                ? QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=%1").arg(kReadBusyMs)
                : QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(kWriteBusyMs));
        m_added = true;
        m_ok = db.open();
    }
    ~Db()
    {
        if (!m_added)
            return;
        {
            QSqlDatabase db = QSqlDatabase::database(m_name, false);
            if (db.isOpen())
                db.close();
        }
        QSqlDatabase::removeDatabase(m_name);
    }
    Db(const Db &) = delete;
    Db &operator=(const Db &) = delete;

    bool ok() const { return m_ok; }
    QString error() const { return m_error; }
    QSqlDatabase handle() const { return QSqlDatabase::database(m_name, false); }

    bool run(const QString &sql, const QVariantList &values = { })
    {
        if (!m_ok)
            return false;
        QSqlQuery query(QSqlDatabase::database(m_name, false));
        bool done = query.prepare(sql);
        if (done) {
            for (const QVariant &value : values)
                query.addBindValue(value);
            done = query.exec();
        }
        if (!done)
            m_error = query.lastError().text();
        return done;
    }
    // Every row, or nothing when the file could not be read: a failed read is never "no rows".
    std::optional<QList<QVariantList>> rows(
        const QString &sql, const QVariantList &values = { }, int columns = 1)
    {
        if (!m_ok)
            return std::nullopt;
        QSqlQuery query(QSqlDatabase::database(m_name, false));
        if (!query.prepare(sql)) {
            m_error = query.lastError().text();
            return std::nullopt;
        }
        for (const QVariant &value : values)
            query.addBindValue(value);
        if (!query.exec()) {
            m_error = query.lastError().text();
            return std::nullopt;
        }
        QList<QVariantList> all;
        while (query.next()) {
            QVariantList row;
            for (int i = 0; i < columns; ++i)
                row.append(query.value(i));
            all.append(row);
        }
        if (query.lastError().isValid()) {
            m_error = query.lastError().text();
            return std::nullopt;
        }
        return all;
    }
    // Whether the tables of kept songs are there; nothing when that could not be asked.
    std::optional<bool> keeps()
    {
        const auto found
            = rows(QStringLiteral("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?"),
                { QStringLiteral("kept_songs") });
        if (!found)
            return std::nullopt;
        return !found->isEmpty();
    }

private:
    QString m_name;
    QString m_error;
    bool m_added = false;
    bool m_ok = false;
};

// BEGIN IMMEDIATE, rolled back unless committed.
class Change {
public:
    explicit Change(Db &db)
        : m_db(db)
        , m_open(db.run(QStringLiteral("BEGIN IMMEDIATE")))
    {
    }
    ~Change()
    {
        if (m_open)
            m_db.run(QStringLiteral("ROLLBACK"));
    }
    Change(const Change &) = delete;
    Change &operator=(const Change &) = delete;
    bool open() const { return m_open; }
    bool commit()
    {
        if (!m_open || !m_db.run(QStringLiteral("COMMIT")))
            return false;
        m_open = false;
        return true;
    }

private:
    Db &m_db;
    bool m_open;
};

bool makeTables(Db &db)
{
    return db.run(QStringLiteral(
               "CREATE TABLE IF NOT EXISTS kept_pins (kind INTEGER NOT NULL, id TEXT NOT NULL, "
               "name TEXT, artist TEXT, gone INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (kind, id))"))
        && db.run(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS kept_members (kind INTEGER NOT NULL, id TEXT NOT NULL, "
            "songId TEXT NOT NULL, pos INTEGER NOT NULL, PRIMARY KEY (kind, id, songId))"))
        && db.run(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS kept_songs (songId TEXT PRIMARY KEY, file TEXT, next TEXT, "
            "have INTEGER NOT NULL DEFAULT 0, want INTEGER NOT NULL DEFAULT 0, suffix TEXT, "
            "albumId TEXT, album TEXT, albumArtist TEXT, disc INTEGER, track INTEGER, title TEXT, "
            "mbid TEXT, gone INTEGER NOT NULL DEFAULT 0, said INTEGER NOT NULL DEFAULT 0)"))
        && db.run(QStringLiteral("CREATE TABLE IF NOT EXISTS kept_for (address TEXT NOT NULL)"));
}

bool writeAddress(Db &db, const QUrl &address)
{
    return db.run(QStringLiteral("DELETE FROM kept_for"))
        && db.run(QStringLiteral("INSERT INTO kept_for (address) VALUES (?)"),
            { detail::serverAddressKey(address) });
}

const QString kHeld
    = QStringLiteral("EXISTS (SELECT 1 FROM kept_members m WHERE m.songId = s.songId)");

struct Totals {
    qint64 used = 0; // against the cap: copies, and what is pinned and not fetched yet
    qint64 pending = 0; // still to be fetched: against the drive
    qint64 held = 0; // whole copies
};

// Nothing when the file could not be read: room is then not given away.
std::optional<Totals> totalsOf(Db &db)
{
    const auto keeps = db.keeps();
    if (!keeps)
        return std::nullopt;
    if (!*keeps)
        return Totals { };
    const auto rows = db.rows(QStringLiteral("SELECT COALESCE(SUM(CASE WHEN ") + kHeld
            + QStringLiteral(" THEN max(want, have) ELSE have END), 0), "
                             "COALESCE(SUM(CASE WHEN have <> want AND gone = 0 AND ")
            + kHeld
            + QStringLiteral(" THEN want ELSE 0 END), 0), "
                             "COALESCE(SUM(have), 0) FROM kept_songs s"),
        { }, 3);
    if (!rows || rows->isEmpty())
        return std::nullopt;
    const QVariantList &row = rows->first();
    return Totals { row.at(0).toLongLong(), row.at(1).toLongLong(), row.at(2).toLongLong() };
}

// What the catalogue says of a song.
struct Song {
    qint64 size = 0;
    QString suffix;
    QVariant albumId, album, albumArtist, disc, track, title, mbid;
};

const QString kSongColumns
    = QStringLiteral("id, size, suffix, albumId, album, albumArtist, disc, track, title");

// The catalogue's songs by id; `only` (with `values`) narrows them. Nothing when not readable.
std::optional<QHash<QString, Song>> songsOf(
    Db &db, const QString &only = { }, const QVariantList &values = { })
{
    const auto columns = db.rows(QStringLiteral("PRAGMA table_info(songs)"), { }, 2);
    if (!columns)
        return std::nullopt;
    const bool recorded = std::any_of(columns->cbegin(), columns->cend(),
        [](const QVariantList &row) { return row.at(1).toString() == QLatin1String("mbid"); });
    const auto rows = db.rows(QStringLiteral("SELECT ") + kSongColumns
            + (recorded ? QStringLiteral(", mbid") : QStringLiteral(", NULL"))
            + QStringLiteral(" FROM songs ") + only,
        values, 10);
    if (!rows)
        return std::nullopt;
    QHash<QString, Song> songs;
    songs.reserve(rows->size());
    for (const QVariantList &row : *rows) {
        songs.insert(row.at(0).toString(),
            Song { row.at(1).toLongLong(), row.at(2).toString(), row.at(3), row.at(4), row.at(5),
                row.at(6), row.at(7), row.at(8), row.at(9) });
    }
    return songs;
}

// The songs an album or a list holds in the catalogue, in order, each once.
std::optional<QStringList> listed(Db &db, Pins::Kind kind, const QString &id)
{
    const auto rows = db.rows(kind == Pins::Kind::Album
            ? QStringLiteral("SELECT id FROM songs WHERE albumId = ? ORDER BY disc, track, title")
            : QStringLiteral(
                  "SELECT p.songId FROM playlist_songs p JOIN songs s ON s.id = p.songId "
                  "WHERE p.playlistId = ? ORDER BY p.position"),
        { id });
    if (!rows)
        return std::nullopt;
    QStringList ids;
    QSet<QString> seen;
    for (const QVariantList &row : *rows) {
        const QString song = row.first().toString();
        if (!seen.contains(song)) {
            seen.insert(song);
            ids.append(song);
        }
    }
    return ids;
}

bool addSong(Db &db, const QString &songId, const Song &song)
{
    return db.run(
        QStringLiteral("INSERT OR IGNORE INTO kept_songs (songId, want, suffix, albumId, album, "
                       "albumArtist, disc, track, title, mbid) VALUES (?,?,?,?,?,?,?,?,?,?)"),
        { songId, song.size, song.suffix, song.albumId, song.album, song.albumArtist, song.disc,
            song.track, song.title, song.mbid });
}

bool addMember(Db &db, int kind, const QString &id, const QString &songId, qsizetype pos)
{
    return db.run(QStringLiteral("INSERT OR REPLACE INTO kept_members (kind, id, songId, pos) "
                                 "VALUES (?,?,?,?)"),
        { kind, id, songId, qint64(pos) });
}

QString decimal(qint64 tenths)
{
    return QStringLiteral("%1.%2").arg(tenths / 10).arg(tenths % 10);
}

// RM-PIN's numbers: GB of 10^9 with one decimal, whole MB of 10^6 below that.
QString amount(qint64 bytes, bool up)
{
    const qint64 n = std::max<qint64>(bytes, 0);
    const qint64 mb = n / 1000000 + (up && n % 1000000 ? 1 : 0);
    if (mb < 1000)
        return QStringLiteral("%1 MB").arg(mb);
    const qint64 tenth = 100000000;
    return decimal(n / tenth + (up && n % tenth ? 1 : 0)) + QStringLiteral(" GB");
}

}

struct Pins::Private {
    // The fetch under way: one at a time over all servers.
    struct Flight {
        Server server;
        QString songId;
        QString target; // the name the copy takes; written as partOf(target)
        qint64 want = 0;
        qint64 got = 0;
        int fd = -1;
        std::unique_ptr<Folder> folder;
        QNetworkReply *reply = nullptr;
        bool looked = false; // the head was judged
        bool words = false; // the answer is Navidrome's own, not the song
        QByteArray answer;
    };

    Pins *owner = nullptr;
    QString remoteData; // set once: localCopy reads it from any thread
    QList<Server> servers;
    qint64 cap = kDefaultCap;
    std::function<qint64(const QString &)> freeBytes;
    qint64 margin = kDefaultMargin;
    int timeoutMs = 10000;
    int retryMs = 30000;

    QNetworkAccessManager network;
    QTimer timer;
    std::unique_ptr<Flight> flight;
    QHash<QString, QDeadlineTimer> paused; // server key: nothing asked before then
    QDeadlineTimer diskPause { 0 }; // nothing fetched before then
    QHash<QString, QSet<QString>> blocked; // server key: songs not asked for before its next sync
    QHash<QString, QHash<QString, int>> broke; // server key: how often a song's fetch broke off
    QList<Server> refused; // RM-AUTH
    bool fullSaid = false;
    QSet<QString> folderSaid;

    QString folderOf(const QString &key) const { return remoteData + u'/' + key; }
    QString dbPath(const QString &key) const
    {
        return folderOf(key) + QStringLiteral("/remote.db");
    }
    QString filesPath(const QString &key) const { return folderOf(key) + QStringLiteral("/files"); }

    const Server *serverFor(const QString &key) const
    {
        for (const Server &server : servers) {
            if (server.key == key)
                return &server;
        }
        return nullptr;
    }
    static bool same(const Server &a, const Server &b)
    {
        return a.key == b.key && a.address == b.address && a.apiKey == b.apiKey;
    }
    bool isRefused(const Server &server) const
    {
        return std::any_of(refused.cbegin(), refused.cend(),
            [&server](const Server &other) { return same(other, server); });
    }

    // Every server that has a remote.db, those removed too.
    QStringList keys() const
    {
        QStringList found;
        const QStringList names
            = QDir(remoteData).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const QString &name : names) {
            if (safeKey(name) && QFileInfo::exists(dbPath(name)))
                found.append(name);
        }
        return found;
    }

    // Every server's totals but `without`; nothing when one could not be read.
    std::optional<Totals> totals(const QString &without = { }) const
    {
        Totals all;
        const QStringList found = keys();
        for (const QString &key : found) {
            if (key == without)
                continue;
            Db db(dbPath(key), Db::Read);
            const auto one = totalsOf(db);
            if (!one)
                return std::nullopt;
            all.used += one->used;
            all.pending += one->pending;
            all.held += one->held;
        }
        return all;
    }

    qint64 room(const QString &folder) const
    {
        qint64 free = 0;
        if (freeBytes) {
            free = freeBytes(folder);
        } else {
            QString there = folder;
            while (!QFileInfo::exists(there) && there != QFileInfo(there).absolutePath())
                there = QFileInfo(there).absolutePath();
            free = QStorageInfo(there).bytesAvailable();
        }
        return std::max<qint64>(free, 0) - margin;
    }

    void kick(int ms)
    {
        if (!timer.isActive() || timer.remainingTime() > ms)
            timer.start(ms);
    }

    // Ends the fetch under way; its half copy goes.
    void drop()
    {
        if (!flight)
            return;
        const std::unique_ptr<Flight> was = std::move(flight);
        if (was->reply) {
            was->reply->disconnect(owner);
            was->reply->abort();
            was->reply->deleteLater();
        }
        if (was->fd >= 0)
            ::close(was->fd);
        was->folder->remove(partOf(was->target));
    }

    void verify(const QString &key);
    void purge(const QString &key);
    bool carry(const Server &server);
    void next();
    bool start(const Server &server, const QString &songId, const QString &file,
        const QString &oldNext, const QString &suffix, qint64 want);
    void arrived();
    void ended();
    void failedWrite(int why);
    void brokeOff();
    void notBeforeSync();
    void store();
};

// A copy that is not a plain file of its recorded length is no copy: it is fetched again. A files/
// that is a link, or cannot be opened, says nothing about the copies.
void Pins::Private::verify(const QString &key)
{
    Db db(dbPath(key), Db::Write);
    if (db.keeps() != std::optional<bool>(true))
        return;
    const Folder folder(filesPath(key), false);
    if (!folder.ok() && folder.state() != Folder::Missing)
        return;
    const auto rows = db.rows(
        QStringLiteral("SELECT songId, file, have FROM kept_songs WHERE have > 0"), { }, 3);
    if (!rows)
        return;
    for (const QVariantList &row : *rows) {
        if (!folder.plain(row.at(1).toString(), row.at(2).toLongLong()))
            db.run(
                QStringLiteral("UPDATE kept_songs SET have = 0 WHERE songId = ?"), { row.at(0) });
    }
}

// Removes what no pin holds: the files the row names, then the row. A files/ that cannot be used
// keeps both for later.
void Pins::Private::purge(const QString &key)
{
    Db db(dbPath(key), Db::Write);
    if (db.keeps() != std::optional<bool>(true))
        return;
    const auto rows = db.rows(
        QStringLiteral("SELECT songId, file, next FROM kept_songs s WHERE NOT ") + kHeld, { }, 3);
    if (!rows || rows->isEmpty())
        return;
    if (flight && flight->server.key == key) {
        for (const QVariantList &row : *rows) {
            if (flight && row.at(0).toString() == flight->songId)
                drop();
        }
    }
    const Folder folder(filesPath(key), false);
    if (!folder.ok() && folder.state() != Folder::Missing)
        return;
    for (const QVariantList &row : *rows) {
        const QString file = row.at(1).toString();
        const QString upcoming = row.at(2).toString();
        bool gone = true;
        if (folder.ok()) {
            gone = folder.remove(file);
            gone = folder.remove(upcoming) && gone;
            if (!upcoming.isEmpty())
                gone = folder.remove(partOf(upcoming)) && gone;
        }
        if (gone)
            db.run(QStringLiteral("DELETE FROM kept_songs WHERE songId = ?"), { row.at(0) });
    }
}

// RM-PIN, carried: the pins and copies of a name that is gone, at this server's address, become
// this server's. The receiver's tables first, then the files, then the donor's tables: a crash
// between leaves every copy named, and the next setServers finishes.
bool Pins::Private::carry(const Server &server)
{
    bool carried = false;
    const QString want = detail::serverAddressKey(server.address);
    const QStringList found = keys();
    for (const QString &name : found) {
        if (name == server.key || serverFor(name))
            continue;
        Db donor(dbPath(name), Db::Write);
        if (donor.keeps() != std::optional<bool>(true))
            continue;
        const auto address = donor.rows(QStringLiteral("SELECT address FROM kept_for"));
        if (!address || address->isEmpty() || address->first().first().toString() != want)
            continue;
        const auto pins = donor.rows(
            QStringLiteral("SELECT kind, id, name, artist, gone FROM kept_pins"), { }, 5);
        const auto members
            = donor.rows(QStringLiteral("SELECT kind, id, songId, pos FROM kept_members"), { }, 4);
        const auto songs = donor.rows(
            QStringLiteral("SELECT songId, file, next, have, want, suffix, albumId, album, "
                           "albumArtist, disc, track, title, mbid, gone, said FROM kept_songs"),
            { }, 15);
        if (!pins || !members || !songs || (pins->isEmpty() && songs->isEmpty()))
            continue;
        Db receiver(dbPath(server.key), Db::Create);
        if (!receiver.ok())
            continue;
        const Folder from(filesPath(name), false);
        const Folder to(filesPath(server.key), true);
        if ((!from.ok() && from.state() != Folder::Missing) || !to.ok())
            continue;
        QStringList replaced;
        {
            Change change(receiver);
            bool wrote
                = change.open() && makeTables(receiver) && writeAddress(receiver, server.address);
            for (const QVariantList &p : *pins) {
                wrote = wrote
                    && receiver.run(
                        QStringLiteral("INSERT OR IGNORE INTO kept_pins (kind, id, name, artist, "
                                       "gone) VALUES (?,?,?,?,?)"),
                        p);
            }
            for (const QVariantList &m : *members) {
                wrote = wrote
                    && receiver.run(QStringLiteral("INSERT OR IGNORE INTO kept_members (kind, id, "
                                                   "songId, pos) VALUES (?,?,?,?)"),
                        m);
            }
            for (const QVariantList &s : *songs) {
                if (!wrote)
                    break;
                const auto mine = receiver.rows(
                    QStringLiteral("SELECT file, next, have FROM kept_songs WHERE songId = ?"),
                    { s.at(0) }, 3);
                if (!mine) {
                    wrote = false;
                } else if (mine->isEmpty()) {
                    wrote = receiver.run(
                        QStringLiteral(
                            "INSERT INTO kept_songs (songId, file, next, have, want, suffix, "
                            "albumId, album, albumArtist, disc, track, title, mbid, gone, said) "
                            "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"),
                        s);
                } else {
                    const QString file = mine->first().at(0).toString();
                    const qint64 have = mine->first().at(2).toLongLong();
                    if (s.at(3).toLongLong() > 0 && file != s.at(1).toString()
                        && !(have > 0 && to.plain(file, have))) {
                        replaced << file << mine->first().at(1).toString();
                        wrote = receiver.run(
                            QStringLiteral("UPDATE kept_songs SET file = ?, next = NULL, have = ? "
                                           "WHERE songId = ?"),
                            { s.at(1), s.at(3), s.at(0) });
                    }
                }
            }
            if (!wrote || !change.commit())
                continue;
        }
        carried = true;
        for (const QString &old : std::as_const(replaced)) {
            if (!old.isEmpty()) {
                to.remove(old);
                to.remove(partOf(old));
            }
        }
        bool moved = true;
        for (const QVariantList &s : *songs) {
            const QString file = s.at(1).toString();
            const QString upcoming = s.at(2).toString();
            const auto mine = receiver.rows(
                QStringLiteral("SELECT file FROM kept_songs WHERE songId = ?"), { s.at(0) });
            if (!mine || mine->isEmpty()) {
                moved = false;
                continue;
            }
            if (!from.ok())
                continue;
            if (!upcoming.isEmpty()) {
                from.remove(partOf(upcoming));
                if (upcoming != file)
                    from.remove(upcoming);
            }
            if (file.isEmpty())
                continue;
            if (mine->first().first().toString() == file)
                moved = from.move(file, to, file) && moved;
            else
                moved = from.remove(file) && moved; // the receiver has its own copy of this song
        }
        if (!moved)
            continue;
        Change change(donor);
        if (change.open() && donor.run(QStringLiteral("DELETE FROM kept_members"))
            && donor.run(QStringLiteral("DELETE FROM kept_pins"))
            && donor.run(QStringLiteral("DELETE FROM kept_songs"))
            && donor.run(QStringLiteral("DELETE FROM kept_for")))
            change.commit();
    }
    return carried;
}

// The next fetch, if there is one and none is under way.
void Pins::Private::next()
{
    if (flight)
        return;
    if (!diskPause.hasExpired()) {
        kick(int(diskPause.remainingTime()) + 1);
        return;
    }
    bool noRoom = false;
    for (const Server &server : std::as_const(servers)) {
        const QString key = server.key;
        if (!safeKey(key) || isRefused(server) || !QFileInfo::exists(dbPath(key))
            || !detail::addressProblem(server.address).isEmpty())
            continue;
        const auto wait = paused.constFind(key);
        if (wait != paused.constEnd() && !wait->hasExpired()) {
            kick(int(wait->remainingTime()) + 1);
            continue;
        }
        std::optional<QList<QVariantList>> rows;
        {
            Db db(dbPath(key), Db::Read);
            if (db.keeps() != std::optional<bool>(true))
                continue;
            rows = db.rows(
                QStringLiteral("SELECT songId, file, next, suffix, want FROM kept_songs s "
                               "WHERE gone = 0 AND want > 0 AND have <> want AND ")
                    + kHeld + QStringLiteral(" ORDER BY rowid"),
                { }, 5);
        }
        if (!rows)
            continue;
        const QSet<QString> skipped = blocked.value(key);
        rows->removeIf(
            [&skipped](const QVariantList &row) { return skipped.contains(row.at(0).toString()); });
        if (rows->isEmpty())
            continue;
        // one that broke off goes behind those that did not
        const QHash<QString, int> tries = broke.value(key);
        std::stable_sort(rows->begin(), rows->end(), [&tries](const auto &a, const auto &b) {
            return tries.value(a.at(0).toString()) < tries.value(b.at(0).toString());
        });
        const Folder folder(filesPath(key), true);
        if (!folder.ok()) {
            paused.insert(key, QDeadlineTimer(retryMs));
            kick(retryMs);
            if (folder.state() == Folder::Link && !folderSaid.contains(key)) {
                folderSaid.insert(key);
                emit owner->said(
                    key, Pins::tr("The folder for kept songs is a link, and is not used."));
                return kick(0);
            }
            continue;
        }
        const qint64 spare = room(filesPath(key));
        for (const QVariantList &row : std::as_const(*rows)) {
            const qint64 want = row.at(4).toLongLong();
            if (want > spare) {
                noRoom = true;
                continue;
            }
            if (!start(server, row.at(0).toString(), row.at(1).toString(), row.at(2).toString(),
                    row.at(3).toString(), want)) {
                paused.insert(key, QDeadlineTimer(retryMs));
                kick(retryMs);
            }
            return;
        }
        if (noRoom) {
            diskPause = QDeadlineTimer(retryMs);
            kick(retryMs);
            if (!fullSaid) {
                fullSaid = true;
                emit owner->said(key, Pins::fullWords());
            }
            return;
        }
    }
}

bool Pins::Private::start(const Server &server, const QString &songId, const QString &file,
    const QString &oldNext, const QString &suffix, qint64 want)
{
    auto one = std::make_unique<Flight>();
    one->server = server;
    one->songId = songId;
    one->want = want;
    one->folder = std::make_unique<Folder>(filesPath(server.key), true);
    if (!one->folder->ok())
        return false;
    // the old copy's name when its end is still right (the new one then replaces it), else the
    // name a try before this one took, else a new one
    const QString end = ownSuffix(suffix);
    if (ownName(file) && suffixOf(file) == end)
        one->target = file;
    else if (ownName(oldNext) && suffixOf(oldNext) == end)
        one->target = oldNext;
    else
        one->target = newName(end);
    if (!oldNext.isEmpty() && oldNext != one->target) {
        if (!one->folder->remove(partOf(oldNext))
            || (oldNext != file && !one->folder->remove(oldNext)))
            return false;
    }
    {
        // named in the table before anything is made
        Db db(dbPath(server.key), Db::Write);
        if (!db.run(QStringLiteral("UPDATE kept_songs SET next = ? WHERE songId = ?"),
                { one->target, songId }))
            return false;
    }
    if (!one->folder->remove(partOf(one->target)))
        return false;
    one->fd = one->folder->createNew(partOf(one->target));
    if (one->fd < 0)
        return false;

    QNetworkRequest request
        = detail::buildRequest(server.address, QStringLiteral("stream"), timeoutMs);
    request.setRawHeader("Accept-Encoding", "identity"); // the lengths are of the file's bytes
    one->reply = network.post(request,
        detail::formBody(server.apiKey,
            { { QStringLiteral("id"), songId },
                { QStringLiteral("format"), QStringLiteral("raw") } }));
    one->reply->setReadBufferSize(kReadHold);
    QObject::connect(one->reply, &QNetworkReply::readyRead, owner, [this] { arrived(); });
    QObject::connect(one->reply, &QNetworkReply::finished, owner, [this] { ended(); });
    flight = std::move(one);
    return true;
}

// What has come: to the half copy, or aside when it is Navidrome's own words.
void Pins::Private::arrived()
{
    if (!flight || !flight->reply)
        return;
    QNetworkReply *reply = flight->reply;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200)
        return; // judged at the end
    if (!flight->looked) {
        flight->looked = true;
        const QString type = reply->header(QNetworkRequest::ContentTypeHeader).toString();
        flight->words = type.startsWith(QLatin1String("application/json"), Qt::CaseInsensitive)
            || type.startsWith(QLatin1String("application/xml"), Qt::CaseInsensitive)
            || type.startsWith(QLatin1String("text/xml"), Qt::CaseInsensitive);
        const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
        if (!flight->words && length.isValid() && length.toLongLong() != flight->want)
            return notBeforeSync();
    }
    if (flight->words) {
        flight->answer += reply->read(kAnswerCap - flight->answer.size());
        if (flight->answer.size() >= kAnswerCap)
            return notBeforeSync();
        return;
    }
    for (;;) {
        const QByteArray bytes = reply->read(256 * 1024);
        if (bytes.isEmpty())
            return;
        flight->got += bytes.size();
        if (flight->got > flight->want)
            return notBeforeSync();
        qsizetype done = 0;
        while (done < bytes.size()) {
            const ssize_t n
                = ::write(flight->fd, bytes.constData() + done, size_t(bytes.size() - done));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return failedWrite(n < 0 ? errno : ENOSPC);
            done += n;
        }
    }
}

void Pins::Private::ended()
{
    if (!flight || !flight->reply)
        return;
    const Flight *one = flight.get();
    arrived(); // what is still buffered
    if (flight.get() != one)
        return;
    QNetworkReply *reply = flight->reply;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 || reply->error() != QNetworkReply::NoError)
        return brokeOff();
    if (flight->words) {
        const QJsonObject top = QJsonDocument::fromJson(flight->answer)
                                    .object()
                                    .value(QStringLiteral("subsonic-response"))
                                    .toObject();
        if (top.value(QStringLiteral("status")).toString() != QLatin1String("failed"))
            return brokeOff();
        const int code
            = top.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
        if (code >= 40 && code <= 44) {
            refused.append(flight->server);
            drop();
            return kick(0);
        }
        return notBeforeSync();
    }
    if (flight->got != flight->want)
        return notBeforeSync();
    store();
}

void Pins::Private::brokeOff()
{
    const QString key = flight->server.key;
    ++broke[key][flight->songId];
    drop();
    paused.insert(key, QDeadlineTimer(retryMs));
    kick(0);
}

void Pins::Private::notBeforeSync()
{
    blocked[flight->server.key].insert(flight->songId);
    drop();
    kick(0);
}

void Pins::Private::failedWrite(int why)
{
    const QString key = flight->server.key;
    drop();
    diskPause = QDeadlineTimer(retryMs);
    kick(retryMs);
    if (fullSaid)
        return;
    fullSaid = true;
    const bool full = why == ENOSPC || why == EDQUOT || why == EFBIG;
    emit owner->said(key,
        full ? Pins::fullWords()
             : Pins::tr("A kept song could not be written: %1").arg(qt_error_string(why)));
}

// The half copy is whole: on the drive first, then the name, then the table.
void Pins::Private::store()
{
    if (::fdatasync(flight->fd) != 0)
        return failedWrite(errno);
    const int closed = ::close(flight->fd);
    flight->fd = -1;
    if (closed != 0)
        return failedWrite(errno);
    const QString key = flight->server.key;
    // files/ may have been moved or made a link while the song came
    const Folder now(filesPath(key), false);
    if (!now.sameAs(*flight->folder))
        return brokeOff();
    QString old;
    {
        Db db(dbPath(key), Db::Write);
        const auto row
            = db.rows(QStringLiteral("SELECT file FROM kept_songs s WHERE songId = ? AND next = ? "
                                     "AND want = ? AND ")
                    + kHeld,
                { flight->songId, flight->target, flight->want });
        if (!row)
            return brokeOff();
        if (row->isEmpty()) {
            drop(); // the pin, or what the song should be, changed meanwhile
            return kick(0);
        }
        old = row->first().first().toString();
        if (!now.rename(partOf(flight->target), flight->target))
            return failedWrite(errno);
        if (!db.run(QStringLiteral(
                        "UPDATE kept_songs SET file = ?, next = NULL, have = ? WHERE songId = ?"),
                { flight->target, flight->want, flight->songId }))
            return brokeOff(); // `next` still names the file: the next try replaces it
    }
    if (old != flight->target)
        now.remove(old);
    broke[key].remove(flight->songId);
    fullSaid = false;
    flight->reply->deleteLater();
    flight.reset();
    kick(0);
    emit owner->changed(key);
}

Pins::Pins(const QString &remoteData, QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->owner = this;
    d->remoteData = QDir::cleanPath(QFileInfo(remoteData).absoluteFilePath());
    d->network.setProxy(QNetworkProxy::NoProxy);
    d->timer.setSingleShot(true);
    connect(&d->timer, &QTimer::timeout, this, [this] { d->next(); });
}

Pins::~Pins()
{
    d->drop();
    delete d;
}

void Pins::setServers(const QList<Server> &servers)
{
    if (d->flight) {
        const bool still = std::any_of(servers.cbegin(), servers.cend(),
            [this](const Server &server) { return Private::same(server, d->flight->server); });
        if (!still)
            d->drop();
    }
    d->servers = servers;
    QStringList touched;
    for (const Server &server : servers) {
        if (!safeKey(server.key))
            continue;
        if (QFileInfo::exists(d->dbPath(server.key))) {
            Db db(d->dbPath(server.key), Db::Write);
            if (db.keeps() == std::optional<bool>(true)) {
                Change change(db);
                if (change.open() && writeAddress(db, server.address))
                    change.commit();
            }
        }
        if (d->carry(server))
            touched.append(server.key);
        d->verify(server.key);
        d->purge(server.key);
    }
    d->kick(0);
    for (const QString &key : std::as_const(touched))
        emit changed(key);
}

void Pins::setCapBytes(qint64 bytes)
{
    d->cap = bytes;
}

void Pins::setDriveRoom(std::function<qint64(const QString &)> freeBytes, qint64 margin)
{
    d->freeBytes = std::move(freeBytes);
    d->margin = margin;
}

void Pins::setTimeoutMs(int ms)
{
    if (ms > 0)
        d->timeoutMs = ms;
}

void Pins::setRetryMs(int ms)
{
    d->retryMs = ms;
}

bool Pins::pin(const QString &serverKey, Kind kind, const QString &id, QString *error)
{
    const auto refuse = [error](const QString &words) {
        if (error)
            *error = words;
        return false;
    };
    const QString unknown = kind == Kind::Album
        ? tr("The album is not in Navidrome's catalogue.")
        : tr("The playlist is not in Navidrome's catalogue.");
    if (!safeKey(serverKey) || !QFileInfo::exists(d->dbPath(serverKey)))
        return refuse(unknown);
    {
        Db db(d->dbPath(serverKey), Db::Write);
        const auto named = db.rows(kind == Kind::Album
                ? QStringLiteral("SELECT name, artist FROM albums WHERE id = ?")
                : QStringLiteral("SELECT name, '' FROM playlists WHERE id = ?"),
            { id }, 2);
        if (!named || named->isEmpty())
            return refuse(unknown);
        const Folder folder(d->filesPath(serverKey), true);
        if (folder.state() == Folder::Link)
            return refuse(tr("The folder for kept songs is a link, and is not used."));
        if (!folder.ok())
            return refuse(tr("The folder for kept songs cannot be used."));
        const auto cannot
            = [&] { return refuse(tr("The kept songs could not be written: %1").arg(db.error())); };
        const auto members = listed(db, kind, id);
        const auto songs = songsOf(db);
        if (!members || !songs)
            return cannot();
        Change change(db);
        if (!change.open() || !makeTables(db))
            return cannot();
        const auto held = db.rows(QStringLiteral("SELECT songId FROM kept_songs"));
        const auto others = d->totals(serverKey);
        const auto own = totalsOf(db);
        if (!held || !own || !others)
            return refuse(tr("The room the kept songs take could not be read."));
        QSet<QString> have;
        for (const QVariantList &row : *held)
            have.insert(row.first().toString());
        qint64 need = 0;
        for (const QString &song : *members) {
            if (!have.contains(song))
                need += std::max<qint64>(songs->value(song).size, 0);
        }
        const qint64 left = d->cap - own->used - others->used;
        if (need > 0 && need > left)
            return refuse(capWords(need, left, d->cap));
        const qint64 spare = d->room(d->filesPath(serverKey)) - own->pending - others->pending;
        if (need > 0 && need > spare)
            return refuse(driveWords(need, spare));
        bool wrote = db.run(QStringLiteral("INSERT OR REPLACE INTO kept_pins (kind, id, name, "
                                           "artist, gone) VALUES (?,?,?,?,0)"),
            { int(kind), id, named->first().at(0), named->first().at(1) });
        for (qsizetype i = 0; wrote && i < members->size(); ++i) {
            const Song song = songs->value(members->at(i));
            wrote = addMember(db, int(kind), id, members->at(i), i)
                && (song.size <= 0 || addSong(db, members->at(i), song));
        }
        if (const Server *server = d->serverFor(serverKey))
            wrote = wrote && writeAddress(db, server->address);
        if (!wrote || !change.commit())
            return cannot();
    }
    d->folderSaid.remove(serverKey);
    d->verify(serverKey);
    d->kick(0);
    emit changed(serverKey);
    return true;
}

void Pins::unpin(const QString &serverKey, Kind kind, const QString &id)
{
    if (!safeKey(serverKey))
        return;
    QString failed;
    {
        Db db(d->dbPath(serverKey), Db::Write);
        if (db.keeps() != std::optional<bool>(true))
            return;
        Change change(db);
        const bool wrote = change.open()
            && db.run(QStringLiteral("DELETE FROM kept_members WHERE kind = ? AND id = ?"),
                { int(kind), id })
            && db.run(QStringLiteral("DELETE FROM kept_pins WHERE kind = ? AND id = ?"),
                { int(kind), id })
            && change.commit();
        if (!wrote)
            failed = db.error();
    }
    if (!failed.isEmpty()) {
        emit said(serverKey, tr("The kept songs could not be written: %1").arg(failed));
        return;
    }
    d->purge(serverKey);
    d->kick(0);
    emit changed(serverKey);
}

QList<Pins::Pinned> Pins::pins(const QString &serverKey) const
{
    QList<Pinned> all;
    if (!safeKey(serverKey))
        return all;
    Db db(d->dbPath(serverKey), Db::Read);
    if (db.keeps() != std::optional<bool>(true))
        return all;
    const auto rows = db.rows(
        QStringLiteral("SELECT p.kind, p.id, p.name, p.artist, p.gone, COUNT(m.songId), "
                       "COALESCE(SUM(s.have > 0), 0) FROM kept_pins p "
                       "LEFT JOIN kept_members m ON m.kind = p.kind AND m.id = p.id "
                       "LEFT JOIN kept_songs s ON s.songId = m.songId GROUP BY p.kind, p.id"),
        { }, 7);
    if (!rows)
        return all;
    for (const QVariantList &row : *rows) {
        Pinned one;
        one.kind = row.at(0).toInt() == int(Kind::Playlist) ? Kind::Playlist : Kind::Album;
        one.id = row.at(1).toString();
        one.name = row.at(2).toString();
        one.artist = row.at(3).toString();
        one.gone = row.at(4).toInt() != 0;
        one.songs = row.at(5).toInt();
        one.whole = row.at(6).toInt();
        all.append(one);
    }
    std::sort(all.begin(), all.end(), [](const Pinned &a, const Pinned &b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        const QString left = a.name.toCaseFolded();
        const QString right = b.name.toCaseFolded();
        return left != right ? left < right : a.id < b.id;
    });
    return all;
}

QString Pins::localCopy(const QString &path) const
{
    const auto song = parseSongUri(path);
    if (!song || !safeKey(song->first))
        return { };
    Db db(d->dbPath(song->first), Db::Read);
    const auto rows
        = db.rows(QStringLiteral("SELECT file, have FROM kept_songs WHERE songId = ? AND have > 0"),
            { song->second }, 2);
    if (!rows || rows->isEmpty())
        return { };
    const QString name = rows->first().at(0).toString();
    const Folder folder(d->filesPath(song->first), false);
    if (!folder.plain(name, rows->first().at(1).toLongLong()))
        return { };
    return d->filesPath(song->first) + u'/' + name;
}

qint64 Pins::bytesHeld(const QString &serverKey) const
{
    if (serverKey.isEmpty()) {
        const auto all = d->totals();
        return all ? all->held : 0;
    }
    if (!safeKey(serverKey))
        return 0;
    Db db(d->dbPath(serverKey), Db::Read);
    const auto one = totalsOf(db);
    return one ? one->held : 0;
}

void Pins::catalogueSynced(const QString &serverKey, const SyncReport &report)
{
    if (!safeKey(serverKey) || !QFileInfo::exists(d->dbPath(serverKey)))
        return;
    d->blocked.remove(serverKey);
    d->broke.remove(serverKey);
    d->folderSaid.remove(serverKey);
    // Only such a report proves that what is not there was taken away.
    const bool proof = report.completed && !report.removalsHeld && report.songs > 0;
    d->verify(serverKey);
    int newlyGone = 0;
    int unfit = 0;
    {
        Db db(d->dbPath(serverKey), Db::Write);
        if (db.keeps() != std::optional<bool>(true))
            return;
        const auto songs = songsOf(db);
        const auto albums = db.rows(QStringLiteral("SELECT id, name, artist FROM albums"), { }, 3);
        const auto lists
            = db.rows(QStringLiteral("SELECT id, name, partial FROM playlists"), { }, 3);
        const auto others = d->totals(serverKey);
        if (!songs || !albums || !lists || !others)
            return;
        Change change(db);
        if (!change.open())
            return;

        // 1. the ids that vanished, matched again; what is not found keeps its copy
        const auto kept = db.rows(
            QStringLiteral("SELECT songId, albumId, album, albumArtist, disc, track, title, mbid, "
                           "said FROM kept_songs"),
            { }, 9);
        if (!kept)
            return;
        QSet<QString> ids;
        for (const QVariantList &row : *kept)
            ids.insert(row.at(0).toString());
        for (const QVariantList &row : *kept) {
            const QString was = row.at(0).toString();
            QString now = was;
            if (!songs->contains(was)) {
                const detail::SongKeys keys { row.at(1), row.at(2), row.at(3), row.at(4), row.at(5),
                    row.at(6), row.at(7) };
                QString found;
                // a song another copy already has is not taken for this one
                if (!detail::findAgain(db.handle(), was, keys, &found) || ids.contains(found)) {
                    if (!proof)
                        continue;
                    newlyGone += row.at(8).toInt() ? 0 : 1;
                    if (!db.run(QStringLiteral(
                                    "UPDATE kept_songs SET gone = 1, said = 1 WHERE songId = ?"),
                            { was }))
                        return;
                    continue;
                }
                now = found;
                ids.insert(now);
                if (!db.run(QStringLiteral("UPDATE kept_songs SET songId = ? WHERE songId = ?"),
                        { now, was })
                    || !db.run(
                        QStringLiteral(
                            "UPDATE OR REPLACE kept_members SET songId = ? WHERE songId = ?"),
                        { now, was }))
                    return;
            }
            const Song song = songs->value(now);
            if (!db.run(QStringLiteral("UPDATE kept_songs SET gone = 0, said = 0, suffix = ?, "
                                       "albumId = ?, album = ?, albumArtist = ?, disc = ?, "
                                       "track = ?, title = ?, mbid = ? WHERE songId = ?"),
                    { song.suffix, song.albumId, song.album, song.albumArtist, song.disc,
                        song.track, song.title, song.mbid, now }))
                return;
        }

        // 2. the pins: an album that changed its id, and what each holds now
        const auto pins
            = db.rows(QStringLiteral("SELECT kind, id, name, artist FROM kept_pins"), { }, 4);
        if (!pins)
            return;
        for (const QVariantList &pin : *pins) {
            const int kind = pin.at(0).toInt();
            QString id = pin.at(1).toString();
            QVariant name = pin.at(2);
            QVariant artist = pin.at(3);
            bool there = false;
            bool partial = false;
            if (kind == int(Kind::Album)) {
                const auto albumOf = [&](const QString &wanted) -> const QVariantList * {
                    for (const QVariantList &album : *albums) {
                        if (album.at(0).toString() == wanted)
                            return &album;
                    }
                    return nullptr;
                };
                const QVariantList *album = albumOf(id);
                if (!album) {
                    // by its songs, else by its album artist and name when one album fits
                    const auto members = db.rows(
                        QStringLiteral("SELECT songId FROM kept_members WHERE kind = ? AND id = ?"),
                        { kind, id });
                    if (!members)
                        return;
                    QSet<QString> theirs;
                    for (const QVariantList &row : *members) {
                        const auto song = songs->constFind(row.first().toString());
                        if (song != songs->constEnd() && !song->albumId.toString().isEmpty())
                            theirs.insert(song->albumId.toString());
                    }
                    if (theirs.size() == 1) {
                        album = albumOf(*theirs.cbegin());
                    } else if (!name.toString().isEmpty()) {
                        int fits = 0;
                        for (const QVariantList &other : *albums) {
                            if (other.at(1).toString() == name.toString()
                                && other.at(2).toString() == artist.toString()) {
                                album = &other;
                                ++fits;
                            }
                        }
                        if (fits != 1)
                            album = nullptr;
                    }
                }
                if (album) {
                    there = true;
                    name = album->at(1);
                    artist = album->at(2);
                    const QString now = album->at(0).toString();
                    if (now != id) {
                        if (!db.run(QStringLiteral("UPDATE OR IGNORE kept_members SET id = ? "
                                                   "WHERE kind = ? AND id = ?"),
                                { now, kind, id })
                            || !db.run(QStringLiteral(
                                           "DELETE FROM kept_members WHERE kind = ? AND id = ?"),
                                { kind, id })
                            || !db.run(
                                QStringLiteral("DELETE FROM kept_pins WHERE kind = ? AND id = ?"),
                                { kind, id }))
                            return;
                        id = now;
                    }
                }
            } else {
                for (const QVariantList &list : *lists) {
                    if (list.at(0).toString() == id) {
                        there = true;
                        name = list.at(1);
                        partial = list.at(2).toInt() != 0;
                    }
                }
            }
            if (!db.run(QStringLiteral("INSERT OR REPLACE INTO kept_pins (kind, id, name, artist, "
                                       "gone) VALUES (?,?,?,?,?)"),
                    { kind, id, name, artist, there ? 0 : 1 }))
                return;
            if (!there)
                continue;
            const auto fresh
                = listed(db, kind == int(Kind::Album) ? Kind::Album : Kind::Playlist, id);
            const auto old = db.rows(
                QStringLiteral("SELECT m.songId, s.songId IS NOT NULL FROM kept_members m "
                               "LEFT JOIN kept_songs s ON s.songId = m.songId "
                               "WHERE m.kind = ? AND m.id = ? ORDER BY m.pos"),
                { kind, id }, 2);
            if (!fresh || !old)
                return;
            const QSet<QString> now(fresh->cbegin(), fresh->cend());
            qsizetype pos = 0;
            for (const QString &song : *fresh) {
                if (!addMember(db, kind, id, song, pos++))
                    return;
            }
            for (const QVariantList &row : *old) {
                const QString song = row.at(0).toString();
                if (now.contains(song))
                    continue;
                // It leaves the pin only when it has no copy to lose, or when it is on the server
                // and the report (and a list shown whole) prove that the pin no longer holds it.
                const bool leaves = songs->contains(song) ? proof && !partial : !row.at(1).toBool();
                if (leaves ? !db.run(QStringLiteral("DELETE FROM kept_members WHERE kind = ? AND "
                                                    "id = ? AND songId = ?"),
                                 { kind, id, song })
                           : !addMember(db, kind, id, song, pos++))
                    return;
            }
        }

        // 3. new and changed songs, as far as they fit
        const auto own = totalsOf(db);
        const auto members = db.rows(
            QStringLiteral("SELECT m.songId, s.songId IS NOT NULL, s.want, s.have "
                           "FROM kept_members m LEFT JOIN kept_songs s ON s.songId = m.songId "
                           "ORDER BY m.kind, m.id, m.pos"),
            { }, 4);
        if (!own || !members)
            return;
        qint64 left = d->cap - own->used - others->used;
        qint64 spare = d->room(d->filesPath(serverKey)) - own->pending - others->pending;
        QSet<QString> seen;
        for (const QVariantList &row : *members) {
            const QString id = row.at(0).toString();
            const auto song = songs->constFind(id);
            if (song == songs->constEnd() || song->size <= 0 || seen.contains(id))
                continue;
            seen.insert(id);
            const bool rowed = row.at(1).toBool();
            const qint64 want = row.at(2).toLongLong();
            if (rowed && want == song->size)
                continue;
            const qint64 more = song->size - (rowed ? std::max(want, row.at(3).toLongLong()) : 0);
            if (more > 0 && (more > left || song->size > spare)) {
                ++unfit;
                continue;
            }
            left -= std::max<qint64>(more, 0);
            spare -= song->size;
            if (rowed ? !db.run(QStringLiteral("UPDATE kept_songs SET want = ? WHERE songId = ?"),
                            { song->size, id })
                      : !addSong(db, id, *song))
                return;
        }
        if (!change.commit())
            return;
    }

    // 4. then what may be removed
    d->purge(serverKey);
    if (d->flight && d->flight->server.key == serverKey) {
        Db db(d->dbPath(serverKey), Db::Read);
        const auto row = db.rows(
            QStringLiteral("SELECT 1 FROM kept_songs WHERE songId = ? AND want = ? AND next = ? "
                           "AND gone = 0"),
            { d->flight->songId, d->flight->want, d->flight->target });
        if (!row || row->isEmpty())
            d->drop();
    }
    d->kick(0);
    if (newlyGone > 0)
        emit said(serverKey, goneWords(newlyGone));
    if (unfit > 0)
        emit said(serverKey, unfitWords(unfit));
    emit changed(serverKey);
}

QString Pins::capWords(qint64 need, qint64 left, qint64 cap)
{
    return tr("This needs %1, and %2 of the %3 for kept songs is left.")
        .arg(amount(need, true), amount(left, false), amount(cap, false));
}

QString Pins::driveWords(qint64 need, qint64 spare)
{
    return tr("This needs %1, and the disk has %2 to spare.")
        .arg(amount(need, true), amount(spare, false));
}

QString Pins::goneWords(int count)
{
    return count == 1 ? tr("1 kept song is no longer on the server")
                      : tr("%1 kept songs are no longer on the server").arg(count);
}

QString Pins::unfitWords(int count)
{
    return count == 1 ? tr("1 song of a pinned list does not fit, and is not kept")
                      : tr("%1 songs of pinned lists do not fit, and are not kept").arg(count);
}

QString Pins::fullWords()
{
    return tr("The disk is full: pinned songs are not being fetched.");
}

}
