#include "remote/pins.h"

#include "remote/remote_p.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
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
#include <climits>
#include <memory>
#include <optional>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// RM-PIN (docs/spec/remote.md). What is kept belongs to a server's address: in
// <remoteData>/kept/<hash of the address>/, kept.db holds kept_pins (the pins), kept_members (the
// songs each pin holds), kept_songs (one row for each song that has, or is to have, a copy; want 0
// is one that did not fit) and kept_for (the address). The catalogue, <remoteData>/<key>/remote.db,
// is only read. A copy's name is linuxBee's own, and nothing is written, renamed or removed in
// files/ but through `Folder`, which takes no other name and never goes through a files/ that is a
// link. A kept.db that cannot be read says nothing: nothing there is fetched, written or removed.
// Nothing here logs, and no error text of a reply is kept: it can carry the address (RM-SECRET).
//
// Threads: localCopy reads d->remoteData, which is set once, and d->places under its lock;
// everything else is the owner's.
namespace linuxbee::remote {

namespace {

constexpr qint64 kDefaultCap = qint64(20) * 1000 * 1000 * 1000;
constexpr qint64 kMost = qint64(1) << 60; // more than any drive holds
constexpr qint64 kDefaultMargin = qint64(1000) * 1000 * 1000;
constexpr qint64 kAnswerCap = 64 * 1024; // the most read of an answer that is not audio
constexpr qint64 kReadHold = 1024 * 1024;
constexpr qint64 kFloor = 64 * 1024; // the least a fetch brings in kFloorLimits time limits
constexpr int kFloorLimits = 3;
constexpr qint64 kLongestWait = 60 * 60 * 1000; // a song's, after it broke off again and again
constexpr int kWriteBusyMs = 500; // on the window's thread: a short wait for another writer
constexpr int kReadBusyMs = 500;
constexpr int kAudioBusyMs = 50; // localCopy: the stream is taken when the list is not free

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
    // What a plain file of ours takes; 0 when there is none at the name.
    qint64 takes(const QString &name) const
    {
        struct stat at { };
        return ok() && ownName(name)
                && ::fstatat(m_fd, QFile::encodeName(name).constData(), &at, AT_SYMLINK_NOFOLLOW)
                    == 0
                && S_ISREG(at.st_mode)
            ? std::min(qint64(at.st_size), kMost)
            : 0;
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

// Makes a folder and those above it that are missing; what is made is the owner's alone.
bool makeFolders(const QString &folder)
{
    QStringList madeHere;
    for (QString up = folder; !QFileInfo::exists(up); up = QFileInfo(up).absolutePath())
        madeHere.prepend(up);
    if (!QDir().mkpath(folder))
        return false;
    for (const QString &made : std::as_const(madeHere))
        QFile::setPermissions(
            made, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return true;
}

// A connection to one database for the length of one call.
class Db {
public:
    enum Mode { Read, Write, Create };
    Db(const QString &path, Mode mode, int readBusyMs = kReadBusyMs)
        : m_name(QStringLiteral("linuxbee-remote-pins-%1").arg(nextConnection.fetch_add(1)))
    {
        if (!QFileInfo::exists(path)) {
            if (mode != Create)
                return;
            // the folder and the file are the owner's alone
            if (!makeFolders(QFileInfo(path).absolutePath()))
                return;
            QFile made(path);
            if (made.open(QIODevice::WriteOnly))
                made.close();
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name);
        db.setDatabaseName(path);
        db.setConnectOptions(mode == Read
                ? QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=%1").arg(readBusyMs)
                : QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(kWriteBusyMs));
        m_added = true;
        m_ok = db.open();
        if (!m_ok)
            m_error = db.lastError().text();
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
        && db.run(QStringLiteral("CREATE TABLE IF NOT EXISTS kept_for (address TEXT NOT NULL)"))
        && db.run(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS kept_members_song ON kept_members (songId)"));
}

bool writeAddress(Db &db, const QUrl &address)
{
    return db.run(QStringLiteral("DELETE FROM kept_for"))
        && db.run(QStringLiteral("INSERT INTO kept_for (address) VALUES (?)"),
            { detail::serverAddressKey(address) });
}

const QString kHeld
    = QStringLiteral("EXISTS (SELECT 1 FROM kept_members m WHERE m.songId = s.songId)");

// The name of an address's folder. It never changes: another would lose sight of every copy.
QString folderName(const QString &addressText)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(addressText.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString listPath(const QString &place)
{
    return place + QStringLiteral("/kept.db");
}

QString filesPath(const QString &place)
{
    return place + QStringLiteral("/files");
}

// Whether files/ holds a name of linuxBee's; true too when it cannot be told. A files/ that is a
// link is not looked into.
bool holdsNames(const QString &files)
{
    const QByteArray path = QFile::encodeName(files);
    struct stat at { };
    if (::lstat(path.constData(), &at) != 0)
        return errno != ENOENT;
    if (!S_ISDIR(at.st_mode))
        return false;
    DIR *folder = ::opendir(path.constData());
    if (!folder)
        return true;
    bool found = false;
    errno = 0;
    while (const dirent *entry = ::readdir(folder)) {
        if (ownName(QFile::decodeName(entry->d_name))) {
            found = true;
            break;
        }
        errno = 0;
    }
    found = found || errno != 0;
    ::closedir(folder);
    return found;
}

// The bytes of linuxBee's own files in files/, by their names, half copies or not; nothing when it
// cannot be listed. A files/ that is a link is not looked into.
std::optional<qint64> bytesOfNames(const QString &files, bool halfCopies)
{
    const QByteArray path = QFile::encodeName(files);
    struct stat at { };
    if (::lstat(path.constData(), &at) != 0)
        return errno == ENOENT ? std::optional<qint64>(0) : std::nullopt;
    if (!S_ISDIR(at.st_mode))
        return 0;
    DIR *folder = ::opendir(path.constData());
    if (!folder)
        return std::nullopt;
    qint64 sum = 0;
    errno = 0;
    while (const dirent *entry = ::readdir(folder)) {
        const QString name = QFile::decodeName(entry->d_name);
        if (ownName(name) && (halfCopies || !name.endsWith(QLatin1String(".part")))) {
            if (::fstatat(::dirfd(folder), entry->d_name, &at, AT_SYMLINK_NOFOLLOW) != 0)
                break;
            if (S_ISREG(at.st_mode))
                sum = std::min(sum + std::min(qint64(at.st_size), kMost), kMost);
        }
        errno = 0;
    }
    const bool all = errno == 0;
    ::closedir(folder);
    return all ? std::optional(sum) : std::nullopt;
}

// "Nothing is kept" and "it cannot be told" are two answers.
struct Look {
    enum State { Nothing, Kept, Unread };
    State state = Nothing;
    QString why; // when Unread
};

// Creates nothing. The connection may write, so that a list a stop left half written is put right.
Look lookAt(const QString &place)
{
    const auto unread = [](const QString &why) { return Look { Look::Unread, why }; };
    const auto without
        = [&](const QString &why) { return holdsNames(filesPath(place)) ? unread(why) : Look { }; };
    struct stat at { };
    if (::lstat(QFile::encodeName(listPath(place)).constData(), &at) != 0) {
        if (errno != ENOENT)
            return unread(qt_error_string(errno));
        return without(Pins::tr("the list of them is not there"));
    }
    Db db(listPath(place), Db::Write);
    const auto tables
        = db.rows(QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' AND name IN "
                                 "('kept_pins', 'kept_members', 'kept_songs', 'kept_for')"));
    if (!tables)
        return unread(db.error());
    if (tables->isEmpty())
        return without(Pins::tr("the list of them is empty"));
    if (tables->size() != 4)
        return unread(Pins::tr("the list of them is damaged"));
    const auto address = db.rows(QStringLiteral("SELECT address FROM kept_for"));
    if (!address)
        return unread(db.error());
    if (address->isEmpty()
        || folderName(address->first().first().toString()) != QFileInfo(place).fileName())
        return unread(Pins::tr("the list of them is another address's"));
    return Look { Look::Kept, { } };
}

struct Totals {
    qint64 used = 0; // against the cap: copies, and what is pinned and not fetched yet
    qint64 pending = 0; // still to be fetched: against the drive
    qint64 held = 0; // whole copies
};

// Nothing when the file could not be read: room is then not given away.
std::optional<Totals> totalsOf(Db &db)
{
    // TOTAL, not SUM: SUM fails on a sum past a qint64.
    const auto rows = db.rows(QStringLiteral("SELECT TOTAL(CASE WHEN ") + kHeld
            + QStringLiteral(" THEN max(want, have) ELSE have END), "
                             "TOTAL(CASE WHEN have <> want AND gone = 0 AND ")
            + kHeld
            + QStringLiteral(" THEN want ELSE 0 END), "
                             "TOTAL(have) FROM kept_songs s"),
        { }, 3);
    if (!rows || rows->isEmpty())
        return std::nullopt;
    const QVariantList &row = rows->first();
    const auto bounded = [](const QVariant &sum) {
        return qint64(std::clamp(sum.toDouble(), 0.0, double(kMost)));
    };
    return Totals { bounded(row.at(0)), bounded(row.at(1)), bounded(row.at(2)) };
}

// Two sums, neither past kMost.
qint64 added(qint64 a, qint64 b)
{
    return std::min(a + b, kMost);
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

// Whether a sync of this address stored the catalogue: under a name given again it is another
// server's until then.
enum class Whose { Own, NotOwn, Unread };

Whose whoseIs(Db &catalogue, const QUrl &address)
{
    const auto table = catalogue.rows(QStringLiteral(
        "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'catalogue_for'"));
    if (!table)
        return Whose::Unread;
    if (table->isEmpty())
        return Whose::NotOwn;
    const auto rows = catalogue.rows(QStringLiteral("SELECT address FROM catalogue_for"));
    if (!rows)
        return Whose::Unread;
    return rows->size() == 1
            && rows->first().first().toString() == detail::serverAddressKey(address)
        ? Whose::Own
        : Whose::NotOwn;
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
        QString place;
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
    mutable QMutex lock; // for places, which localCopy reads from any thread
    QHash<QString, QString> places; // server key: the folder of its address
    QList<Server> servers;
    qint64 cap = kDefaultCap;
    std::function<qint64(const QString &)> freeBytes;
    qint64 margin = kDefaultMargin;
    int timeoutMs = 10000;
    int retryMs = 30000;

    QNetworkAccessManager network;
    QTimer timer;
    std::unique_ptr<Flight> flight;
    QHash<QString, QDeadlineTimer> paused; // place: nothing asked before then
    QDeadlineTimer diskPause { 0 }; // nothing fetched before then
    QHash<QString, QSet<QString>> blocked; // place: songs not asked for before its next sync
    // A song whose fetch broke off: how often, and when it is asked for again.
    struct Broke {
        int times = 0;
        QDeadlineTimer until { 0 };
    };
    QHash<QString, QHash<QString, Broke>> broke; // place: by song
    QTimer floor; // while a fetch is under way
    qint64 floorMark = 0; // the bytes that had come at its last look
    bool cannotSaid = false; // once a run: a copy could not be made or take its name
    bool unreadSaid = false; // once a run: a list could not be read
    bool roomSaid = false; // once a run: a sync did not take new songs, the room not known
    QSet<QString> unread; // places whose list could not be read at the last look
    QList<Server> refused; // RM-AUTH
    bool fullSaid = false;
    bool capSaid = false; // once a run: the cap keeps songs out
    bool shutSaid = false; // once a run: a files/ cannot be listed or used
    QSet<QString> folderSaid;

    QString keptFolder() const { return remoteData + QStringLiteral("/kept"); }
    QString cataloguePath(const QString &key) const
    {
        return remoteData + u'/' + key + QStringLiteral("/remote.db");
    }
    QString placeFor(const Server &server) const
    {
        return keptFolder() + u'/' + folderName(detail::serverAddressKey(server.address));
    }
    // Empty for a server that was not given.
    QString placeOf(const QString &key) const
    {
        const QMutexLocker held(&lock);
        return places.value(key);
    }

    // Empty for a server that was not given.
    QUrl addressOf(const QString &key) const
    {
        QUrl address;
        for (const Server &server : servers) {
            if (server.key == key)
                address = server.address;
        }
        return address;
    }

    static QString shutWords(const QString &where)
    {
        return Pins::tr("Pinned songs are not being fetched. %1").arg(roomWords(where));
    }

    static QString roomWords(const QString &where)
    {
        return Pins::tr("The room the kept songs take could not be read: %1").arg(where);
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

    // The folders of all addresses, those of removed servers too; nothing when kept/ cannot be
    // listed.
    std::optional<QStringList> allPlaces() const
    {
        static const QRegularExpression named(QStringLiteral("\\A[0-9a-f]{64}\\z"));
        const QDir kept(keptFolder());
        if (kept.exists() && !kept.isReadable())
            return std::nullopt;
        QStringList all;
        const QStringList names = kept.entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const QString &name : names) {
            if (named.match(name).hasMatch())
                all.append(keptFolder() + u'/' + name);
        }
        return all;
    }

    // Every address's totals but `without`'s; nothing when they cannot be told, and then `where`
    // says whose: the host of a server in the settings, else a folder. A removed server's list that
    // cannot be read is nobody's to put right: its files are counted.
    std::optional<Totals> totals(const QString &without = { }, QString *where = nullptr) const
    {
        const auto cannot = [this, where](const QString &place, const QString &folder) {
            if (where) {
                *where = folder;
                for (const Server &server : servers) {
                    if (safeKey(server.key) && placeFor(server) == place)
                        *where = server.address.host();
                }
            }
            return std::nullopt;
        };
        const auto folders = allPlaces();
        if (!folders)
            return cannot({ }, keptFolder());
        Totals all;
        for (const QString &place : *folders) {
            if (place == without)
                continue;
            const Look look = lookAt(place);
            if (look.state == Look::Nothing)
                continue;
            std::optional<Totals> one;
            if (look.state == Look::Kept) {
                Db db(listPath(place), Db::Read);
                one = totalsOf(db);
            }
            if (!one) {
                const bool listed = std::any_of(
                    servers.cbegin(), servers.cend(), [this, &place](const Server &server) {
                        return safeKey(server.key) && placeFor(server) == place;
                    });
                const auto bytes = listed ? std::nullopt : bytesOfNames(filesPath(place), true);
                if (!bytes)
                    return cannot(place, filesPath(place));
                one = Totals { *bytes, 0, *bytes };
            }
            all.used = added(all.used, one->used);
            all.pending = added(all.pending, one->pending);
            all.held = added(all.held, one->held);
        }
        return all;
    }

    // What the copies of all addresses take, by their files alone: no list is opened, so one that
    // is held or damaged holds nothing up. Nothing when a files/ cannot be listed; `where` then
    // names it.
    std::optional<qint64> bytesInFiles(QString *where) const
    {
        const auto folders = allPlaces();
        if (!folders) {
            *where = keptFolder();
            return std::nullopt;
        }
        qint64 sum = 0;
        for (const QString &place : *folders) {
            const auto one = bytesOfNames(filesPath(place), false);
            if (!one) {
                *where = filesPath(place);
                return std::nullopt;
            }
            sum = added(sum, *one);
        }
        return sum;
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
        floor.stop();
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

    bool unreadable(const QString &key, const QString &place, const QString &why);
    void verify(const QString &place);
    void purge(const QString &place);
    void next();
    bool start(const Server &server, const QString &place, const QString &songId,
        const QString &file, const QString &oldNext, const QString &suffix, qint64 want);
    void arrived();
    void ended();
    void failedWrite(int why);
    void driveFailed(const QString &key, int why);
    void songFailed(const QString &place, const QString &songId);
    void cannotKeep(const QString &key, const QString &place, const QString &songId, int why);
    void slow();
    void brokeOff();
    void notBeforeSync();
    void store();
};

// Said once a run, and true when it was said now; looked at again after the wait.
bool Pins::Private::unreadable(const QString &key, const QString &place, const QString &why)
{
    unread.insert(place);
    paused.insert(place, QDeadlineTimer(retryMs));
    kick(retryMs);
    if (unreadSaid)
        return false;
    unreadSaid = true;
    emit owner->said(key, Pins::tr("The kept songs could not be read: %1").arg(why));
    return true;
}

// A copy that is not a plain file of its recorded length is no copy: it is fetched again. A files/
// that is a link, or cannot be opened, says nothing about the copies.
void Pins::Private::verify(const QString &place)
{
    Db db(listPath(place), Db::Write);
    const Folder folder(filesPath(place), false);
    if (!folder.ok() && folder.state() != Folder::Missing)
        return;
    const auto rows
        = db.rows(QStringLiteral("SELECT songId, file, have, want, next FROM kept_songs"), { }, 5);
    if (!rows)
        return;
    // A name of ours is only ever given to a whole file (rename), so a file of the length wanted is
    // the copy, whatever the table was last told: files/ was away for a moment, or linuxBee stopped
    // between the name and the table.
    QList<std::pair<QString, QVariantList>> changes;
    for (const QVariantList &row : *rows) {
        const qint64 have = row.at(2).toLongLong();
        const qint64 want = row.at(3).toLongLong();
        if (have > 0 && folder.plain(row.at(1).toString(), have))
            continue;
        const QString now = want <= 0                  ? QString()
            : folder.plain(row.at(1).toString(), want) ? row.at(1).toString()
            : folder.plain(row.at(4).toString(), want) ? row.at(4).toString()
                                                       : QString();
        if (!now.isEmpty() && (row.at(1).toString().isEmpty() || now == row.at(1).toString()))
            changes.append(
                { QStringLiteral(
                      "UPDATE kept_songs SET file = ?, next = NULL, have = ? WHERE songId = ?"),
                    { now, want, row.at(0) } });
        else if (have != 0)
            changes.append({ QStringLiteral("UPDATE kept_songs SET have = 0 WHERE songId = ?"),
                { row.at(0) } });
    }
    if (changes.isEmpty())
        return;
    Change change(db); // one write for all: one a song holds the window for seconds
    bool wrote = change.open();
    for (const auto &[sql, values] : std::as_const(changes))
        wrote = wrote && db.run(sql, values);
    if (wrote)
        change.commit();
}

// Removes what no pin holds: the files the row names, then the row. A files/ that cannot be used
// keeps both for later.
void Pins::Private::purge(const QString &place)
{
    Db db(listPath(place), Db::Write);
    const auto rows = db.rows(
        QStringLiteral("SELECT songId, file, next FROM kept_songs s WHERE NOT ") + kHeld, { }, 3);
    if (!rows || rows->isEmpty())
        return;
    if (flight && flight->place == place) {
        for (const QVariantList &row : *rows) {
            if (flight && row.at(0).toString() == flight->songId)
                drop();
        }
    }
    const Folder folder(filesPath(place), false);
    if (!folder.ok() && folder.state() != Folder::Missing)
        return;
    // files/ away: a row that names a file stays, and goes on naming it, until the folder is there.
    // One write for all. A stop in between leaves rows whose files are gone: the next purge takes
    // them.
    Change change(db);
    if (!change.open())
        return;
    for (const QVariantList &row : *rows) {
        const QString file = row.at(1).toString();
        const QString upcoming = row.at(2).toString();
        bool gone = file.isEmpty() && upcoming.isEmpty();
        if (folder.ok()) {
            gone = folder.remove(file);
            gone = folder.remove(upcoming) && gone;
            if (!upcoming.isEmpty())
                gone = folder.remove(partOf(upcoming)) && gone;
        }
        if (gone)
            db.run(QStringLiteral("DELETE FROM kept_songs WHERE songId = ?"), { row.at(0) });
    }
    change.commit();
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
    QString noRoom; // a server with a song the drive has no room for
    QString noCap; // a server with a song the cap keeps out
    std::optional<qint64> inFiles; // told once, before the first fetch that adds
    const QList<Server> now = servers; // said() may change them
    for (const Server &server : now) {
        const QString key = server.key;
        // one whose key was not read is asked nothing
        if (!safeKey(key) || server.apiKey.isEmpty() || isRefused(server)
            || !detail::addressProblem(server.address).isEmpty())
            continue;
        const QString place = placeFor(server);
        const auto wait = paused.constFind(place);
        if (wait != paused.constEnd() && !wait->hasExpired()) {
            kick(int(wait->remainingTime()) + 1);
            continue;
        }
        const Look look = lookAt(place);
        if (look.state == Look::Unread) {
            if (unreadable(key, place, look.why))
                return kick(0);
            continue;
        }
        if (unread.remove(place) && look.state == Look::Kept) {
            // it can be read again: what a start does, then on
            verify(place);
            purge(place);
            kick(0);
            emit owner->changed(key);
            return;
        }
        if (look.state == Look::Nothing)
            continue;
        std::optional<QList<QVariantList>> rows;
        QString why;
        {
            Db db(listPath(place), Db::Read);
            rows = db.rows(
                QStringLiteral("SELECT songId, file, next, suffix, want FROM kept_songs s "
                               "WHERE gone = 0 AND want > 0 AND have <> want AND ")
                    + kHeld + QStringLiteral(" ORDER BY rowid"),
                { }, 5);
            why = db.error();
        }
        if (!rows) {
            if (unreadable(key, place, why))
                return kick(0);
            continue;
        }
        const QSet<QString> skipped = blocked.value(place);
        const QHash<QString, Broke> tries = broke.value(place);
        rows->removeIf([this, &skipped, &tries](const QVariantList &row) {
            const QString song = row.at(0).toString();
            if (skipped.contains(song))
                return true;
            const auto one = tries.constFind(song);
            if (one == tries.constEnd() || one->until.hasExpired())
                return false;
            kick(int(one->until.remainingTime()) + 1); // the soonest of them
            return true;
        });
        if (rows->isEmpty())
            continue;
        // one that broke off goes behind those that did not
        std::stable_sort(rows->begin(), rows->end(), [&tries](const auto &a, const auto &b) {
            return tries.value(a.at(0).toString()).times < tries.value(b.at(0).toString()).times;
        });
        const Folder folder(filesPath(place), true);
        if (!folder.ok()) {
            paused.insert(place, QDeadlineTimer(retryMs));
            kick(retryMs);
            if (folder.state() == Folder::Link && !folderSaid.contains(place)) {
                folderSaid.insert(place);
                emit owner->said(
                    key, Pins::tr("The folder for kept songs is a link, and is not used."));
                return kick(0);
            }
            if (folder.state() != Folder::Link && !shutSaid) {
                shutSaid = true;
                emit owner->said(key, shutWords(filesPath(place)));
                return kick(0);
            }
            continue;
        }
        const qint64 spare = room(filesPath(place));
        for (const QVariantList &row : std::as_const(*rows)) {
            const qint64 want = row.at(4).toLongLong();
            // RM-PIN: no fetch passes the cap, whatever could not be counted when it was taken on
            // The file this fetch replaces does not count against it, damaged or not.
            const qint64 more = want - folder.takes(row.at(1).toString());
            if (more > 0) {
                QString where;
                if (!inFiles)
                    inFiles = bytesInFiles(&where);
                if (!inFiles) {
                    kick(retryMs);
                    if (!shutSaid) {
                        shutSaid = true;
                        emit owner->said(key, shutWords(where));
                    }
                    return;
                }
                if (more > cap - *inFiles) {
                    if (noCap.isEmpty())
                        noCap = key;
                    continue; // asked again at the next unpin, sync, start or new cap
                }
            }
            if (want > spare) {
                if (noRoom.isEmpty())
                    noRoom = key;
                continue; // it holds back no other, of this server or of another
            }
            if (!start(server, place, row.at(0).toString(), row.at(1).toString(),
                    row.at(2).toString(), row.at(3).toString(), want)) {
                paused.insert(place, QDeadlineTimer(retryMs));
                kick(retryMs);
            }
            return;
        }
    }
    // nothing else is left to fetch
    if (!noRoom.isEmpty()) {
        kick(retryMs);
        if (!fullSaid) {
            fullSaid = true;
            emit owner->said(noRoom, Pins::fullWords());
        }
    }
    if (!noCap.isEmpty() && !capSaid) {
        capSaid = true;
        emit owner->said(noCap,
            Pins::tr("The room for kept songs is used up: pinned songs are not being fetched."));
    }
}

bool Pins::Private::start(const Server &server, const QString &place, const QString &songId,
    const QString &file, const QString &oldNext, const QString &suffix, qint64 want)
{
    auto one = std::make_unique<Flight>();
    one->server = server;
    one->place = place;
    one->songId = songId;
    one->want = want;
    one->folder = std::make_unique<Folder>(filesPath(place), true);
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
    // What cannot be removed or made here is this song's failure, not the server's.
    const auto cannot = [this, &server, &place, &songId](int why) {
        const QString key = server.key; // said() may change the servers
        cannotKeep(key, place, songId, why);
        return true;
    };
    if (!oldNext.isEmpty() && oldNext != one->target) {
        if (!one->folder->remove(partOf(oldNext))
            || (oldNext != file && !one->folder->remove(oldNext)))
            return cannot(errno);
    }
    {
        // named in the table before anything is made
        Db db(listPath(place), Db::Write);
        if (!db.run(QStringLiteral("UPDATE kept_songs SET next = ? WHERE songId = ?"),
                { one->target, songId }))
            return false;
    }
    if (!one->folder->remove(partOf(one->target)))
        return cannot(errno);
    one->fd = one->folder->createNew(partOf(one->target));
    if (one->fd < 0)
        return cannot(errno);

    QNetworkRequest request
        = detail::buildRequest(server.address, QStringLiteral("stream"), timeoutMs);
    request.setRawHeader("Accept-Encoding", "identity"); // the lengths are of the file's bytes
    one->reply = network.post(request,
        detail::formBody(server.apiKey,
            { { QStringLiteral("id"), songId },
                { QStringLiteral("format"), QStringLiteral("raw") } }));
    one->reply->setReadBufferSize(kReadHold);
    // the head too: an answer that is not the song is judged at once
    QObject::connect(one->reply, &QNetworkReply::metaDataChanged, owner, [this] { arrived(); });
    QObject::connect(one->reply, &QNetworkReply::readyRead, owner, [this] { arrived(); });
    QObject::connect(one->reply, &QNetworkReply::finished, owner, [this] { ended(); });
    flight = std::move(one);
    floorMark = 0;
    floor.start(int(std::min<qint64>(qint64(timeoutMs) * kFloorLimits, INT_MAX)));
    return true;
}

// RM-PIN, the floor: bytes of any kind of answer count, read or still waiting to be read.
void Pins::Private::slow()
{
    if (!flight || !flight->reply)
        return;
    const qint64 come = flight->got + flight->answer.size() + flight->reply->bytesAvailable();
    if (come - floorMark < kFloor)
        return brokeOff();
    floorMark = come;
}

// What has come: to the half copy, or aside when it is Navidrome's own words.
void Pins::Private::arrived()
{
    if (!flight || !flight->reply)
        return;
    QNetworkReply *reply = flight->reply;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0)
        return; // no head yet, or none ever: judged at the end
    if (status != 200)
        return brokeOff(); // it may have no end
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
    const QString place = flight->place;
    songFailed(place, flight->songId);
    drop();
    paused.insert(place, QDeadlineTimer(retryMs));
    kick(0);
}

// The song waits: the retry time, then double each time it breaks off again, to an hour.
void Pins::Private::songFailed(const QString &place, const QString &songId)
{
    Broke &one = broke[place][songId];
    ++one.times;
    qint64 wait = std::max(retryMs, 0);
    for (int i = 1; i < one.times && wait > 0 && wait < kLongestWait; ++i)
        wait *= 2;
    one.until = QDeadlineTimer(std::min(wait, kLongestWait));
}

// A copy that cannot be made or take its name. No room is the drive's trouble; anything else is
// what is at the name, and holds back this song only.
void Pins::Private::cannotKeep(
    const QString &key, const QString &place, const QString &songId, int why)
{
    if (why == ENOSPC || why == EDQUOT || why == EROFS)
        return driveFailed(key, why);
    songFailed(place, songId);
    kick(0);
    if (cannotSaid)
        return;
    cannotSaid = true;
    emit owner->said(
        key, Pins::tr("A kept song could not be written: %1").arg(qt_error_string(why)));
}

void Pins::Private::notBeforeSync()
{
    blocked[flight->place].insert(flight->songId);
    drop();
    kick(0);
}

void Pins::Private::failedWrite(int why)
{
    const QString key = flight->server.key;
    drop();
    driveFailed(key, why);
}

void Pins::Private::driveFailed(const QString &key, int why)
{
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
    const QString place = flight->place;
    // files/ may have been moved or made a link while the song came
    const Folder now(filesPath(place), false);
    if (!now.sameAs(*flight->folder))
        return brokeOff();
    // and the list may have become one that says nothing
    const Look look = lookAt(place);
    if (look.state != Look::Kept) {
        drop();
        if (look.state == Look::Unread)
            unreadable(key, place, look.why);
        return kick(0);
    }
    QString old;
    {
        Db db(listPath(place), Db::Write);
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
        if (!now.rename(partOf(flight->target), flight->target)) {
            const int why = errno;
            const QString song = flight->songId;
            drop();
            return cannotKeep(key, place, song, why);
        }
        if (!db.run(QStringLiteral(
                        "UPDATE kept_songs SET file = ?, next = NULL, have = ? WHERE songId = ?"),
                { flight->target, flight->want, flight->songId }))
            return brokeOff(); // `next` still names the file: the next try replaces it
    }
    if (old != flight->target)
        now.remove(old);
    broke[place].remove(flight->songId);
    fullSaid = false;
    floor.stop();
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
    connect(&d->floor, &QTimer::timeout, this, [this] { d->slow(); });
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
    QHash<QString, QString> places;
    for (const Server &server : servers) {
        if (safeKey(server.key))
            places.insert(server.key, d->placeFor(server));
    }
    QHash<QString, QString> before;
    {
        const QMutexLocker held(&d->lock);
        before = std::exchange(d->places, places);
    }
    QStringList touched;
    const QList<Server> now = servers; // said() may change them
    for (const Server &server : now) {
        if (!safeKey(server.key))
            continue;
        const QString place = d->placeFor(server);
        const QString was = before.value(server.key);
        const Look look = lookAt(place);
        // a name whose address is another now shows other pins
        if (was != place
            && (look.state == Look::Kept || (!was.isEmpty() && lookAt(was).state == Look::Kept)))
            touched.append(server.key);
        if (look.state == Look::Unread) {
            d->unreadable(server.key, place, look.why);
            continue;
        }
        if (d->unread.remove(place))
            d->paused.remove(place);
        if (look.state == Look::Kept) {
            d->verify(place);
            d->purge(place);
        }
    }
    d->kick(0);
    for (const QString &key : std::as_const(touched))
        emit changed(key);
}

void Pins::setCapBytes(qint64 bytes)
{
    d->cap = bytes;
    d->kick(0);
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
    const QString place = d->placeOf(serverKey);
    if (place.isEmpty())
        return refuse(unknown);
    const auto unreadWords
        = [](const QString &why) { return tr("The kept songs could not be read: %1").arg(why); };
    // before anything is made
    const Look look = lookAt(place);
    if (look.state == Look::Unread)
        return refuse(unreadWords(look.why));
    {
        QVariantList named;
        std::optional<QStringList> members;
        std::optional<QHash<QString, Song>> songs;
        {
            const auto unreadNow
                = [&] { return refuse(tr("Navidrome's catalogue could not be read just now.")); };
            const QString path = d->cataloguePath(serverKey);
            if (!QFileInfo::exists(path))
                return refuse(unknown);
            Db catalogue(path, Db::Read);
            if (!catalogue.run(QStringLiteral("BEGIN"))) // one state of it
                return unreadNow();
            const Whose whose = whoseIs(catalogue, d->addressOf(serverKey));
            if (whose == Whose::Unread)
                return unreadNow();
            if (whose == Whose::NotOwn)
                return refuse(tr("Navidrome's catalogue has not been read from this address yet."));
            const auto found = catalogue.rows(kind == Kind::Album
                    ? QStringLiteral("SELECT name, artist FROM albums WHERE id = ?")
                    : QStringLiteral("SELECT name, '' FROM playlists WHERE id = ?"),
                { id }, 2);
            if (!found)
                return unreadNow();
            if (found->isEmpty())
                return refuse(unknown);
            named = found->first();
            members = listed(catalogue, kind, id);
            if (members)
                songs = songsOf(catalogue);
            if (!members || !songs)
                return unreadNow();
        }
        if (songs->isEmpty())
            return refuse(unknown);
        if (!makeFolders(place))
            return refuse(tr("The folder for kept songs cannot be used."));
        const Folder folder(filesPath(place), true);
        if (folder.state() == Folder::Link)
            return refuse(tr("The folder for kept songs is a link, and is not used."));
        if (!folder.ok())
            return refuse(tr("The folder for kept songs cannot be used."));
        QString where;
        const auto others = d->totals(place, &where);
        if (!others)
            return refuse(Private::roomWords(where));
        Db db(listPath(place), Db::Create);
        const auto cannot
            = [&] { return refuse(tr("The kept songs could not be written: %1").arg(db.error())); };
        Change change(db);
        if (!change.open() || !makeTables(db))
            return cannot();
        const auto held = db.rows(QStringLiteral("SELECT songId, want, have, ") + kHeld
                + QStringLiteral(" FROM kept_songs s"),
            { }, 4);
        const auto own = totalsOf(db);
        if (!held || !own)
            return refuse(tr("The room the kept songs take could not be read."));
        // What a song already counts: all of it when a pin holds it, else only what it has. One
        // that no pin holds, or that did not fit, must fit like a new song.
        QHash<QString, qint64> counted;
        QSet<QString> pinned;
        for (const QVariantList &row : *held) {
            const QString song = row.at(0).toString();
            if (row.at(3).toInt() && row.at(1).toLongLong() > 0)
                pinned.insert(song);
            else
                counted.insert(song, std::clamp<qint64>(row.at(2).toLongLong(), 0, kMost));
        }
        qint64 need = 0;
        for (const QString &song : *members) {
            if (pinned.contains(song))
                continue;
            const qint64 size = std::clamp<qint64>(songs->value(song).size, 0, kMost);
            need = added(need, std::max<qint64>(size - counted.value(song), 0));
        }
        const qint64 left = d->cap - own->used - others->used;
        if (need > 0 && need > left)
            return refuse(capWords(need, left, d->cap));
        const qint64 spare = d->room(filesPath(place)) - own->pending - others->pending;
        if (need > 0 && need > spare)
            return refuse(driveWords(need, spare));
        bool wrote = db.run(QStringLiteral("INSERT OR REPLACE INTO kept_pins (kind, id, name, "
                                           "artist, gone) VALUES (?,?,?,?,0)"),
            { int(kind), id, named.at(0), named.at(1) });
        for (qsizetype i = 0; wrote && i < members->size(); ++i) {
            const QString songId = members->at(i);
            const Song song = songs->value(songId);
            wrote = addMember(db, int(kind), id, songId, i)
                && (song.size <= 0 || addSong(db, songId, song));
            if (wrote && song.size > 0 && counted.contains(songId))
                wrote = db.run(
                    QStringLiteral("UPDATE kept_songs SET want = ?, gone = 0 WHERE songId = ?"),
                    { song.size, songId });
        }
        for (const Server &server : std::as_const(d->servers)) {
            if (server.key == serverKey)
                wrote = wrote && writeAddress(db, server.address);
        }
        if (!wrote || !change.commit())
            return cannot();
    }
    d->folderSaid.remove(place);
    d->verify(place);
    d->kick(0);
    emit changed(serverKey);
    return true;
}

void Pins::unpin(const QString &serverKey, Kind kind, const QString &id)
{
    const QString place = d->placeOf(serverKey);
    if (place.isEmpty())
        return;
    const Look look = lookAt(place);
    if (look.state == Look::Unread) {
        d->unreadable(serverKey, place, look.why);
        return;
    }
    if (look.state == Look::Nothing)
        return;
    QString failed;
    {
        Db db(listPath(place), Db::Write);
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
    d->purge(place);
    d->kick(0);
    emit changed(serverKey);
}

QList<Pins::Pinned> Pins::pins(const QString &serverKey) const
{
    QList<Pinned> all;
    const QString place = d->placeOf(serverKey);
    if (place.isEmpty() || lookAt(place).state != Look::Kept)
        return all;
    Db db(listPath(place), Db::Read);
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
    if (!song)
        return { };
    const QString place = d->placeOf(song->first);
    if (place.isEmpty())
        return { };
    Db db(listPath(place), Db::Read, kAudioBusyMs);
    const auto rows = db.rows(QStringLiteral("SELECT file, have, (SELECT address FROM kept_for) "
                                             "FROM kept_songs WHERE songId = ? AND have > 0"),
        { song->second }, 3);
    if (!rows || rows->isEmpty()
        || folderName(rows->first().at(2).toString()) != QFileInfo(place).fileName())
        return { };
    const QString name = rows->first().at(0).toString();
    const Folder folder(filesPath(place), false);
    if (!folder.plain(name, rows->first().at(1).toLongLong()))
        return { };
    return filesPath(place) + u'/' + name;
}

qint64 Pins::bytesHeld(const QString &serverKey) const
{
    if (serverKey.isEmpty()) {
        const auto all = d->totals();
        return all ? all->held : 0;
    }
    const QString place = d->placeOf(serverKey);
    if (place.isEmpty() || lookAt(place).state != Look::Kept)
        return 0;
    Db db(listPath(place), Db::Read);
    const auto one = totalsOf(db);
    return one ? one->held : 0;
}

void Pins::catalogueSynced(const QString &serverKey, const SyncReport &report)
{
    const QString place = d->placeOf(serverKey);
    if (place.isEmpty())
        return;
    d->blocked.remove(place);
    d->folderSaid.remove(place);
    d->kick(0); // the fetch goes on, whatever follows
    const Look look = lookAt(place);
    if (look.state == Look::Unread) {
        d->unreadable(serverKey, place, look.why);
        return;
    }
    if (look.state == Look::Nothing)
        return;
    // Only such a report proves that what is not there was taken away.
    const bool proof = report.completed && !report.removalsHeld && report.songs > 0;
    int newlyGone = 0;
    int unfit = 0;
    int notTaken = 0; // the room is not known
    QString where; // whose list kept it from being known
    QStringList resized; // their waits begin anew
    {
        // read in one state; one that is missing, held or without a song is no news
        Db catalogue(d->cataloguePath(serverKey), Db::Read);
        if (!catalogue.run(QStringLiteral("BEGIN"))
            || whoseIs(catalogue, d->addressOf(serverKey)) != Whose::Own)
            return;
        const auto songs = songsOf(catalogue);
        const auto albums
            = catalogue.rows(QStringLiteral("SELECT id, name, artist FROM albums"), { }, 3);
        const auto lists
            = catalogue.rows(QStringLiteral("SELECT id, name, partial FROM playlists"), { }, 3);
        if (!songs || songs->isEmpty() || !albums || !lists)
            return;
        d->verify(place);
        Db db(listPath(place), Db::Write);
        // Nothing: the room is not known, and none is taken. What needs none goes on.
        const auto others = d->totals(place, &where);
        Change change(db);
        if (!change.open())
            return;

        // 1. the ids that vanished, matched again; what is not found keeps its copy
        const auto kept = db.rows(
            QStringLiteral("SELECT songId, albumId, album, albumArtist, disc, track, title, mbid, "
                           "said, have, file, want FROM kept_songs"),
            { }, 12);
        if (!kept)
            return;
        QSet<QString> ids;
        for (const QVariantList &row : *kept)
            ids.insert(row.at(0).toString());

        // The size of a song's copy. files/ may be away for a moment: a copy that was named and is
        // not found now is not one that never was. 0 is no copy; -1 one of no known size, which no
        // song has.
        const auto copyOf = [](const QVariantList &row) -> qint64 {
            const qint64 have = row.at(9).toLongLong();
            if (have > 0 || row.at(10).toString().isEmpty())
                return have;
            const qint64 want = row.at(11).toLongLong();
            return want > 0 ? want : -1;
        };

        // What each vanished song may be now. A song whose drive is not mounted on the server has
        // vanished too, and the same recording on another album fits it then: a match alone never
        // gives a copy away.
        QHash<QString, QString> again;
        for (const QVariantList &row : *kept) {
            const QString was = row.at(0).toString();
            // a pass that held its removals took no id away: there is nothing to follow
            if (!proof || songs->contains(was))
                continue;
            const detail::SongKeys keys { row.at(1), row.at(2), row.at(3), row.at(4), row.at(5),
                row.at(6), row.at(7) };
            QString found;
            const auto matched = detail::findAgain(catalogue.handle(), was, keys, &found);
            if (!matched)
                return; // a look that failed is not "no"
            // a song another copy already has is not taken for this one
            if (!*matched || ids.contains(found))
                continue;
            const Song song = songs->value(found);
            const QString theirs = song.mbid.toString();
            const QString ours = row.at(7).toString();
            if (theirs.isEmpty() || ours.isEmpty() ? song.title.toString() != row.at(6).toString()
                                                   : theirs.compare(ours, Qt::CaseInsensitive) != 0)
                continue; // another recording
            // a copy that is there goes only to the very same file
            const qint64 have = copyOf(row);
            if (have != 0 && (have < 0 || song.size != have))
                continue;
            again.insert(was, found);
            ids.insert(found);
        }
        const auto held = db.rows(
            QStringLiteral("SELECT m.kind, m.id, m.songId, s.gone, s.want FROM kept_members m "
                           "JOIN kept_songs s ON s.songId = m.songId"),
            { }, 5);
        const auto pinned = db.rows(QStringLiteral("SELECT id FROM kept_pins WHERE kind = 0"));
        if (!held || !pinned)
            return;
        QHash<QString, const QVariantList *> albumRows;
        for (const QVariantList &album : *albums)
            albumRows.insert(album.at(0).toString(), &album);
        QHash<QString, QList<const QVariantList *>> ofAlbum; // an album pin's songs
        QHash<QString, QList<std::pair<int, QString>>> holders; // a song's pins
        for (const QVariantList &row : *held) {
            holders[row.at(2).toString()].append({ row.at(0).toInt(), row.at(1).toString() });
            if (row.at(0).toInt() == int(Kind::Album))
                ofAlbum[row.at(1).toString()].append(&row);
        }
        // An album that is not there has another id only when its songs all moved to one album,
        // each under its own id or as the very same file. Never by name or artist: another release
        // has both. Else it is gone, and keeps everything.
        QHash<QString, QString> albumNow;
        for (const QVariantList &pin : *pinned) {
            const QString id = pin.at(0).toString();
            if (!proof || albumRows.contains(id))
                continue;
            QSet<QString> theirs;
            bool same = true; // every song has moved, by its own id or as the very same file
            int moved = 0;
            const auto its = ofAlbum.value(id);
            for (const QVariantList *row : its) {
                const QString was = row->at(2).toString();
                const auto song = songs->constFind(songs->contains(was) ? was : again.value(was));
                if (song == songs->constEnd()) {
                    same = false;
                    continue;
                }
                ++moved;
                same = same && (songs->contains(was) || song->size == row->at(4).toLongLong());
                theirs.insert(song->albumId.toString());
            }
            if (!moved || theirs.size() != 1)
                continue;
            const QVariantList *album = albumRows.value(*theirs.cbegin());
            if (album && same)
                albumNow.insert(id, album->at(0).toString());
        }
        QSet<QString> wasPinned; // by the id each has after step 1
        for (auto it = holders.keyBegin(); it != holders.keyEnd(); ++it)
            wasPinned.insert(*it);
        QHash<QString, QSet<QString>> listNow;
        bool lookFailed = false; // the songs of a list that could not be read are not "none"
        const auto holdsNow = [&](const std::pair<int, QString> &pin, const QString &song) {
            if (pin.first == int(Kind::Album)) {
                const QString id = albumNow.value(pin.second, pin.second);
                return albumRows.contains(id) && songs->value(song).albumId.toString() == id;
            }
            auto list = listNow.constFind(pin.second);
            if (list == listNow.constEnd()) {
                const auto its = listed(catalogue, Kind::Playlist, pin.second);
                if (!its) {
                    lookFailed = true;
                    return false;
                }
                list = listNow.insert(pin.second, QSet<QString>(its->cbegin(), its->cend()));
            }
            return list->contains(song);
        };

        for (const QVariantList &row : *kept) {
            const QString was = row.at(0).toString();
            QString now = was;
            if (!songs->contains(was)) {
                const QString found = again.value(was);
                const auto pins = holders.value(was);
                const bool follows = !found.isEmpty() && !pins.isEmpty()
                    && std::all_of(pins.cbegin(), pins.cend(),
                        [&](const auto &pin) { return holdsNow(pin, found); });
                if (lookFailed)
                    return;
                if (!follows) {
                    if (!proof)
                        continue;
                    newlyGone += row.at(8).toInt() || pins.isEmpty() ? 0 : 1;
                    if (!db.run(QStringLiteral(
                                    "UPDATE kept_songs SET gone = 1, said = 1 WHERE songId = ?"),
                            { was }))
                        return;
                    continue;
                }
                now = found;
                wasPinned.insert(now);
                if (!db.run(QStringLiteral("UPDATE kept_songs SET songId = ? WHERE songId = ?"),
                        { now, was })
                    || !db.run(
                        QStringLiteral(
                            "UPDATE OR REPLACE kept_members SET songId = ? WHERE songId = ?"),
                        { now, was }))
                    return;
            }
            const Song song = songs->value(now);
            if (!db.run(QStringLiteral("UPDATE kept_songs SET gone = 0, said = 0, suffix = ? "
                                       "WHERE songId = ?"),
                    { song.suffix, now }))
                return;
            // The words a copy is found again by are those of the file it is. A catalogue that says
            // another file is at its id may still hold another server's words (a remote.db with no
            // address, its first pass held), and by those the copy would go to another song.
            const qint64 have = copyOf(row);
            if (have != 0 && (have < 0 || song.size != have))
                continue;
            if (!db.run(QStringLiteral("UPDATE kept_songs SET albumId = ?, album = ?, "
                                       "albumArtist = ?, disc = ?, track = ?, title = ?, mbid = ? "
                                       "WHERE songId = ?"),
                    { song.albumId, song.album, song.albumArtist, song.disc, song.track, song.title,
                        song.mbid, now }))
                return;
        }

        // 2. the pins: an album that changed its id, and what each holds now
        const auto pins
            = db.rows(QStringLiteral("SELECT kind, id, name, artist, gone FROM kept_pins"), { }, 5);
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
                const QVariantList *album = albumRows.value(albumNow.value(id, id));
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
                    { kind, id, name, artist,
                        there       ? 0
                            : proof ? 1
                                    : pin.at(4).toInt() }))
                return;
            if (!there)
                continue;
            const auto fresh
                = listed(catalogue, kind == int(Kind::Album) ? Kind::Album : Kind::Playlist, id);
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

        // 3. new and changed songs, as far as they fit. A row that no pin held counts only what it
        // has, until it has been asked for like a new one.
        const auto holding = db.rows(
            QStringLiteral("SELECT songId, want FROM kept_songs s WHERE ") + kHeld, { }, 2);
        if (!holding)
            return;
        for (const QVariantList &row : *holding) {
            const QString id = row.first().toString();
            if (wasPinned.contains(id))
                continue;
            const qint64 want = row.at(1).toLongLong();
            if (want > 0 && songs->contains(id) && want != songs->value(id).size)
                resized.append(id);
            if (!db.run(QStringLiteral("UPDATE kept_songs SET want = 0 WHERE songId = ?"), { id }))
                return;
        }
        const auto own = totalsOf(db);
        const auto members = db.rows(
            QStringLiteral("SELECT m.songId, s.songId IS NOT NULL, s.want, s.have "
                           "FROM kept_members m LEFT JOIN kept_songs s ON s.songId = m.songId "
                           "ORDER BY m.kind, m.id, m.pos"),
            { }, 4);
        if (!own || !members)
            return;
        qint64 left = others ? d->cap - own->used - others->used : 0;
        qint64 spare = others ? d->room(filesPath(place)) - own->pending - others->pending : 0;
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
            const qint64 more = song->size
                - (rowed ? std::clamp<qint64>(std::max(want, row.at(3).toLongLong()), 0, kMost)
                         : 0);
            if (more > 0 && (more > left || song->size > spare)) {
                ++(others ? unfit : notTaken);
                continue;
            }
            if (rowed && want > 0)
                resized.append(id);
            left -= std::max<qint64>(more, 0);
            spare = std::max(spare - std::min(song->size, kMost), -kMost);
            if (rowed ? !db.run(QStringLiteral("UPDATE kept_songs SET want = ? WHERE songId = ?"),
                            { song->size, id })
                      : !addSong(db, id, *song))
                return;
        }
        if (!change.commit())
            return;
    }

    // 4. then what may be removed
    for (const QString &id : std::as_const(resized))
        d->broke[place].remove(id);
    d->verify(place); // a whole file of a row wanted again is its copy
    d->purge(place);
    if (d->flight && d->flight->place == place) {
        Db db(listPath(place), Db::Read);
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
    if (notTaken > 0 && !d->roomSaid) {
        d->roomSaid = true;
        emit said(serverKey, tr("New songs are not kept. %1").arg(Private::roomWords(where)));
    }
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
    return count == 1 ? tr("1 kept song is gone from the server or was replaced there. Its copy "
                           "stays until you unpin it.")
                      : tr("%1 kept songs are gone from the server or were replaced there. Their "
                           "copies stay until you unpin them.")
                            .arg(count);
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
