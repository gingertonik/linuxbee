#include "library/library.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimeZone>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <map>
#include <optional>
#include <utility>

#include <sys/stat.h>

#include "files/musicfiles.h"
#include "library/library_p.h"
#include "library/mounts.h"
#include "library/setaside.h"
#include "library/store.h"
#include "tags/tagreader.h"

// Getting files into the library: L-SCAN and L-ADD. The folder walk is the
// same list of music files the organiser uses (O-MUSIC), and reading a file is
// what plan 03's reader does; nothing here writes to a music file.
namespace linuxbee {
namespace {

// L-STORE: the library keeps how many pictures a file has and none of their
// bytes, so the read asks for the pictures without their data.
const ReadOptions kLibraryRead { true, false };

// L-STORE: a file's modification time as the library keeps it, UTC to the
// second, which is the form the next scan compares against.
QDateTime fileModified(const QFileInfo &info)
{
    const QDateTime stamp = info.fileTime(QFileDevice::FileModificationTime);
    if (!stamp.isValid())
        return QDateTime();
    return QDateTime::fromSecsSinceEpoch(stamp.toSecsSinceEpoch(), QTimeZone::UTC);
}

// L-SCAN, L-ADD: one file read the way the library stores it: what readTags
// returned, the count of its pictures, and the file's own size and time.
// Returns false, having stored nothing, when the file is not readable as audio.
bool readAsTrack(const QString &path, LibraryTrack *track)
{
    const ReadResult result = readTags(path, kLibraryRead);
    if (result.status != ReadResult::Status::Ok)
        return false;
    const QFileInfo info(path);
    track->path = path;
    track->tags = result.tags;
    track->pictureCount = int(result.tags.pictures.size());
    track->tags.pictures.clear(); // L-STORE: the bytes are never stored
    track->sizeBytes = info.size();
    track->modified = fileModified(info);
    return true;
}

// L-SCAN: every music file in every folder, each file once, in ascending order
// of path. A folder that is not there is an empty folder, and a folder given
// twice, or inside another one, adds nothing twice.
QStringList filesToScan(const QStringList &folders)
{
    QStringList files;
    for (const QString &folder : folders)
        files += findMusicFiles(folder, true);
    files.removeDuplicates();
    files.sort();
    return files;
}

// L-SCAN: does the path lie inside this folder? A folder is a folder and not a
// piece of text, so ".../a" does not reach ".../ab/x.mp3".
bool insideFolder(const QString &path, const QString &folder)
{
    const QString clean = libraryPath(folder);
    return !clean.isEmpty() && path.startsWith(clean + QLatin1Char('/'));
}

bool insideAnyFolder(const QString &path, const QStringList &folders)
{
    for (const QString &folder : folders) {
        if (insideFolder(path, folder))
            return true;
    }
    return false;
}

// L-LOOKIN: what looking at a path says: there, not there (ENOENT or ENOTDIR), or cannot be looked
// at (any other error). The path is followed as QFileInfo::exists follows it.
enum class Presence { There, NotThere, CannotLook };

Presence presenceOf(const QString &path)
{
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) == 0)
        return Presence::There;
    return errno == ENOENT || errno == ENOTDIR ? Presence::NotThere : Presence::CannotLook;
}

// L-LOOKIN: the nearest folder above the path that can be seen.
QString nearestSeenFolder(const QString &path)
{
    QString folder = QFileInfo(path).path();
    while (!folder.isEmpty() && presenceOf(folder) != Presence::There) {
        const QString up = QFileInfo(folder).path();
        if (up == folder)
            return QString();
        folder = up;
    }
    return folder;
}

// L-SCAN, the reader's number: the properties of the sound, as the library keeps them.
bool sameSound(const AudioInfo &a, const AudioInfo &b)
{
    return a.durationMs == b.durationMs && a.bitrateKbps == b.bitrateKbps
        && a.sampleRateHz == b.sampleRateHz && a.channels == b.channels
        && a.bitsPerSample == b.bitsPerSample;
}

// L-PARTS: what the library was known to hold of a track when it was looked
// at, put into `judged` under the track's id. `path` is the path as stored.
void judge(ScanFindings *found, const QString &path, const ScanKnown::Entry &entry)
{
    ScanFindings::Judged was;
    was.path = path;
    was.sizeBytes = entry.sizeBytes;
    was.modified = entry.modified;
    was.missing = entry.missing;
    found->judged.insert(entry.id, was);
}

// L-FOLLOW: the rows a new file may be, by size and time to the second: every track marked
// missing with nothing at its path, and every track just found gone. Each list is in ascending
// order of id.
struct FollowRow {
    qint64 id = 0;
    QString path;
    const ScanKnown::Entry *entry = nullptr;
};
using FollowRows = std::map<std::pair<qint64, qint64>, QList<FollowRow>>;

// L-FOLLOW: the new files held back so far, and what was known of the rows they name.
struct HeldBack {
    QList<ScanFindings::MaybeMoved> files;
    ScanFindings judged;
};

FollowRows followRows(const ScanKnown &known, const QList<qint64> &gone)
{
    const QSet<qint64> goneIds(gone.cbegin(), gone.cend());
    FollowRows rows;
    for (auto entry = known.byPath.cbegin(); entry != known.byPath.cend(); ++entry) {
        if ((!entry->missing && !goneIds.contains(entry->id)) || !entry->modified.isValid())
            continue;
        // L-FOLLOW: a track marked missing whose file is back at its own path is no row a file may
        // be. A track just found gone needs no second look: nothing is there.
        if (entry->missing && QFileInfo::exists(entry.key()))
            continue;
        rows[{ entry->sizeBytes, entry->modified.toSecsSinceEpoch() }].append(
            FollowRow { entry->id, entry.key(), &*entry });
    }
    for (auto &one : rows)
        std::sort(one.second.begin(), one.second.end(),
            [](const FollowRow &a, const FollowRow &b) { return a.id < b.id; });
    return rows;
}

// L-PARTS: what looking at one file finds, put into `found`. A file the
// library does not know is read and is `fresh`; a known file that is marked
// missing and is there is `found`, and is read again when it differs; a known
// file as stored, read by this reader or a later one, is unchanged; one that differs, or that an
// older reader read, is read again (L-SCAN, the reader's number).
void lookAtFile(const QString &path, const ScanKnown &known, const FollowRows &rows,
    ScanFindings *found, HeldBack *held)
{
    const auto entry = known.byPath.constFind(QDir::cleanPath(path));
    if (entry == known.byPath.cend()) {
        LibraryTrack track;
        if (!readAsTrack(path, &track)) {
            // L-LOOKIN: a file that is not there is not "not music".
            if (presenceOf(path) == Presence::There)
                found->notAudio.append(path); // L-SCAN: nothing is stored for it
            return;
        }
        // L-FOLLOW: a file with the size and the time of rows that are missing or gone is held
        // back, and not `fresh`.
        if (track.modified.isValid()) {
            const auto same = rows.find({ track.sizeBytes, track.modified.toSecsSinceEpoch() });
            if (same != rows.cend()) {
                ScanFindings::MaybeMoved maybe;
                maybe.reading = track;
                for (const FollowRow &row : same->second) {
                    maybe.rows.append(row.id);
                    judge(&held->judged, row.path, *row.entry);
                }
                held->files.append(maybe);
                return;
            }
        }
        found->fresh.append(track);
        return;
    }
    // L-LOOKIN: a known file that is not there now is in no count: the second look at what has
    // gone finds it, or the folder is named.
    if (presenceOf(path) != Presence::There)
        return;
    const QFileInfo info(path);
    const bool asStored = info.size() == entry->sizeBytes && fileModified(info) == entry->modified;
    const bool readByOlder = entry->reader < kReaderVersion;
    if (entry->missing) {
        // L-SCAN: a known track marked missing whose file is there is found,
        // and is read again when it differs. It is not also counted as
        // unchanged or updated.
        found->found.append(entry->id);
        judge(found, entry.key(), *entry);
        if (!asStored || readByOlder) {
            ScanFindings::Reread again;
            again.id = entry->id;
            again.wasMissing = true;
            again.onlyTheReader = asStored;
            if (readAsTrack(path, &again.reading))
                found->reread.append(again);
        }
        return;
    }
    // L-SCAN: a known file whose size and time are as stored, and which this reader or a later one
    // read, is unchanged, and is not read.
    if (asStored && !readByOlder) {
        ++found->unchanged;
        return;
    }
    // L-SCAN: a known file that differs, or that an older reader read, is read again.
    ScanFindings::Reread again;
    again.id = entry->id;
    again.onlyTheReader = asStored;
    if (!readAsTrack(path, &again.reading)) {
        // L-LOOKIN: only a file that is there and is not audio
        if (presenceOf(path) == Presence::There)
            found->notAudio.append(path);
        return;
    }
    found->reread.append(again);
    judge(found, entry.key(), *entry);
}

// L-SCAN, L-PARTS: every known track that is not missing, lies inside one of
// the scanned folders, and has no file left; in ascending order of path, the
// order the store keeps (its bytes, not UTF-16 code units).
// L-LOOKIN: a track whose file cannot be looked at for any reason but "no such file" is not gone:
// it is left out, and the nearest folder above it that can be seen goes into `cannotLookIn`.
// `leaveOut` holds ids already found gone, which a second look does not find again.
QList<qint64> goneFromFolders(const ScanKnown &known, const QStringList &folders,
    ScanFindings *found, const QSet<qint64> &leaveOut = { })
{
    QList<std::pair<QByteArray, qint64>> gone;
    for (auto entry = known.byPath.cbegin(); entry != known.byPath.cend(); ++entry) {
        if (entry->missing || leaveOut.contains(entry->id)
            || !insideAnyFolder(entry.key(), folders))
            continue;
        const Presence presence = presenceOf(entry.key());
        if (presence == Presence::There)
            continue;
        if (presence == Presence::CannotLook) {
            const QString folder = nearestSeenFolder(entry.key());
            if (!folder.isEmpty() && !found->cannotLookIn.contains(folder))
                found->cannotLookIn.append(folder);
            continue;
        }
        gone.append({ entry.key().toUtf8(), entry->id });
        judge(found, entry.key(), *entry);
    }
    std::sort(gone.begin(), gone.end());
    QList<qint64> ids;
    for (const auto &one : std::as_const(gone))
        ids.append(one.second);
    return ids;
}

// L-UNPLUGGED: the library folders, and the mount points of the table below them, that look
// unplugged, each once, in ascending order. Rule 1: a mount point of the table inside a library
// folder, nothing mounted there now, no music file in it, known tracks in it. Rule 2: a library
// folder with no music file in it (or not there) where more than half of its known tracks, not
// marked missing, have no file. `files` is every music file the scan found.
QStringList unpluggedFolders(const QStringList &folders, const QStringList &files,
    const ScanKnown &known, const QSet<qint64> &gone)
{
    QSet<QString> found;
    const auto holdsMusic = [&files](const QString &folder) {
        return std::any_of(files.cbegin(), files.cend(),
            [&folder](const QString &file) { return insideFolder(file, folder); });
    };
    // L-FOLLOW (fix-m1b): the size and time to the second of every music file the library does
    // not know, looked at once, and only when a gone track is counted. fix-u1 (N-2): how many files
    // have each size and time, since each excuses one gone track and not every track like it.
    std::map<std::pair<qint64, qint64>, int> unknownFiles;
    bool unknownRead = false;
    const auto readUnknown = [&] {
        if (unknownRead)
            return;
        unknownRead = true;
        for (const QString &file : files) {
            if (known.byPath.contains(QDir::cleanPath(file)))
                continue;
            const QFileInfo info(file);
            const QDateTime stamp = fileModified(info);
            if (stamp.isValid())
                ++unknownFiles[{ info.size(), stamp.toSecsSinceEpoch() }];
        }
    };
    // The known tracks, not marked missing, inside `folder`: how many, and how many have no file
    // that a file found elsewhere would not follow (a moved track is not an unplugged one). Each
    // unknown file is claimed by one gone track, one at a time, in the folder's own count.
    const auto countIn = [&](const QString &folder, int *all, int *noFile) {
        *all = 0;
        *noFile = 0;
        std::map<std::pair<qint64, qint64>, int> claims;
        bool claimsMade = false;
        for (auto entry = known.byPath.cbegin(); entry != known.byPath.cend(); ++entry) {
            if (entry->missing || !insideFolder(entry.key(), folder))
                continue;
            ++*all;
            if (!gone.contains(entry->id))
                continue;
            bool moved = false;
            if (entry->modified.isValid()) {
                readUnknown();
                if (!claimsMade) {
                    claims = unknownFiles;
                    claimsMade = true;
                }
                const auto left
                    = claims.find({ entry->sizeBytes, entry->modified.toSecsSinceEpoch() });
                if (left != claims.end() && left->second > 0) {
                    --left->second;
                    moved = true;
                }
            }
            if (!moved)
                ++*noFile;
        }
    };
    QStringList points;
    QSet<QString> mounted;
    bool tablesRead = false;
    for (const QString &given : folders) {
        const QString folder = libraryPath(given);
        if (folder.isEmpty())
            continue;
        int all = 0, noFile = 0;
        countIn(folder, &all, &noFile);
        // Rule 2.
        if (all > 0 && noFile * 2 > all && !holdsMusic(folder))
            found.insert(folder);
        // Rule 1: only inside the folder; at or above it rule 2 decides.
        if (all == 0)
            continue;
        if (!tablesRead) {
            points = mounts::tableMountPoints();
            mounted = mounts::mountedNow();
            tablesRead = true;
        }
        for (const QString &point : std::as_const(points)) {
            if (!insideFolder(point, folder) || mounted.contains(point) || holdsMusic(point))
                continue;
            int inPoint = 0, none = 0;
            countIn(point, &inPoint, &none);
            if (inPoint > 0)
                found.insert(point);
        }
    }
    QStringList list(found.cbegin(), found.cend());
    list.sort();
    return list;
}

// L-NAMES: the entries inside the scanned folders whose names are not valid
// UTF-8, each folder named once in ascending order.
void findUnreadableNames(const QStringList &folders, ScanFindings *found)
{
    QStringList clean;
    for (const QString &folder : folders) {
        const QString path = libraryPath(folder);
        if (!path.isEmpty())
            clean.append(path);
    }
    const UnreadableNames walk = unreadableNamesBelow(clean);
    found->unreadableNames = walk.names;
    found->unreadableIn = walk.folders;
}

} // namespace

ScanFindings findForScan(
    const QStringList &folders, const ScanKnown &known, const ScanFindOptions &options)
{
    ScanFindings found;
    const bool inParts = options.partSize > 0 && static_cast<bool>(options.part);
    // L-SETASIDE: before any file is looked at, so that a file put back is found by this scan.
    setaside::Swept swept;
    if (options.sweep) {
        QStringList clean;
        for (const QString &folder : folders) {
            const QString path = libraryPath(folder);
            if (!path.isEmpty())
                clean.append(path);
        }
        swept = setaside::sweepSetAside(clean);
    }
    const QStringList files = filesToScan(folders);
    // L-FOLLOW: what has gone is found before the files, so that a new file can be matched to it.
    ScanFindings goneJudged;
    QList<qint64> gone = goneFromFolders(known, folders, &goneJudged);
    // L-UNPLUGGED: a folder that looks unplugged is decided before the following, so that none
    // of its tracks is marked missing or followed. The ids of every track not marked missing
    // inside such a folder are also left out of the second look.
    QStringList unplugged;
    QSet<qint64> unpluggedIds;
    if (!options.emptyMeansGone) {
        unplugged
            = unpluggedFolders(folders, files, known, QSet<qint64>(gone.cbegin(), gone.cend()));
        for (auto entry = known.byPath.cbegin(); entry != known.byPath.cend(); ++entry) {
            if (!entry->missing && insideAnyFolder(entry.key(), unplugged))
                unpluggedIds.insert(entry->id);
        }
        if (!unpluggedIds.isEmpty()) {
            gone.removeIf([&unpluggedIds](qint64 id) { return unpluggedIds.contains(id); });
            for (const qint64 id : std::as_const(unpluggedIds))
                goneJudged.judged.remove(id);
        }
    }
    const FollowRows rows = followRows(known, gone);
    HeldBack held;
    int sinceHandOver = 0;
    for (int index = 0; index < files.size(); ++index) {
        // L-SCAN: before each file, the number of files looked at and the
        // total. False stops the looking, and what was found stays found.
        if (options.progress && !options.progress(index, files.size())) {
            found.cancelled = true;
            break;
        }
        lookAtFile(files.at(index), known, rows, &found, &held);
        // L-PARTS: every partSize files looked at, hand over what was found
        // and start afresh.
        if (inParts && ++sinceHandOver == options.partSize) {
            options.part(found);
            found = ScanFindings { };
            sinceHandOver = 0;
        }
    }
    // L-SCAN, L-NAMES: a cancelled scan leaves out what has gone and claims
    // nothing about names.
    if (!found.cancelled) {
        // L-LOOKIN: what went while the files were looked at is found by a second look, which
        // leaves out the ids the first one found.
        ScanFindings goneLater;
        QSet<qint64> leaveOut(gone.cbegin(), gone.cend());
        leaveOut.unite(unpluggedIds);
        const QList<qint64> later = goneFromFolders(known, folders, &goneLater, leaveOut);
        found.nowMissing = gone + later;
        found.judged.insert(goneLater.judged);
        for (const QString &folder : goneJudged.cannotLookIn + goneLater.cannotLookIn) {
            if (!found.cannotLookIn.contains(folder))
                found.cannotLookIn.append(folder);
        }
        found.cannotLookIn.sort();
        found.unplugged = unplugged; // L-UNPLUGGED: the last part only
        found.maybeMoved = held.files; // L-FOLLOW: the last part only, and none when cancelled
        found.judged.insert(goneJudged.judged);
        found.judged.insert(held.judged.judged);
        findUnreadableNames(folders, &found);
    }
    // L-SETASIDE: the last part only; said even for a stopped scan, since the files have moved.
    found.setAsidePutBack = swept.putBack;
    found.setAsideKept = swept.kept;
    found.leftoversRemoved = swept.removed;
    found.setAsideUnchecked = swept.unchecked;
    found.leftoversUnchecked = swept.leftoversUnchecked;
    for (const setaside::NotPutBackFile &one : std::as_const(swept.notPutBack))
        found.setAsideNotPutBack.append({ one.waiting, one.why });
    return found;
}

ScanReport addedUp(const ScanReport &a, const ScanReport &b)
{
    ScanReport sum = a;
    sum.added += b.added;
    sum.updated += b.updated;
    sum.nowMissing += b.nowMissing;
    sum.found += b.found;
    sum.followed += b.followed;
    sum.unchanged += b.unchanged;
    sum.notAudio += b.notAudio;
    sum.unreadableNames += b.unreadableNames;
    sum.unreadableIn += b.unreadableIn;
    sum.passedOver += b.passedOver;
    sum.cannotLookIn += b.cannotLookIn;
    sum.cannotLookIn.removeDuplicates();
    sum.cannotLookIn.sort();
    sum.unplugged += b.unplugged;
    sum.unplugged.removeDuplicates();
    sum.unplugged.sort();
    sum.setAsidePutBack += b.setAsidePutBack;
    sum.setAsidePutBack.sort();
    sum.setAsideKept += b.setAsideKept;
    sum.setAsideKept.sort();
    sum.leftoversRemoved += b.leftoversRemoved;
    sum.leftoversRemoved.sort();
    sum.setAsideUnchecked += b.setAsideUnchecked;
    sum.setAsideUnchecked.sort();
    sum.leftoversUnchecked += b.leftoversUnchecked;
    sum.leftoversUnchecked.sort();
    sum.setAsideNotPutBack += b.setAsideNotPutBack;
    std::sort(sum.setAsideNotPutBack.begin(), sum.setAsideNotPutBack.end(),
        [](const NotPutBack &x, const NotPutBack &y) { return x.waiting < y.waiting; });
    sum.cancelled = a.cancelled || b.cancelled;
    sum.startUnread = a.startUnread || b.startUnread;
    return sum;
}

// L-READFAIL 3: the old answer, kept for the tests; a failure reads as nothing, said by no one.
ScanKnown Library::scanKnown() const
{
    const auto read = d->store.readScanKnown();
    return read.failed() ? ScanKnown() : read.value();
}

// L-READFAIL 4, 5: a failure is said once, here (until a whole reading succeeds); the scan whose
// start it is looks at no file. A scan's start that is read ends the silence.
LibraryRead<ScanKnown> Library::readScanKnown()
{
    LibraryRead<ScanKnown> read = d->store.readScanKnown();
    d->answered(read.failed(), read.words(), true);
    return read;
}

namespace {

// L-WAIT: the storing of a scan nobody asked for waits the quick wait, and the connection goes
// back to the write wait however the storing ends, stored or refused.
struct QuickWait {
    library::Store &store;
    std::chrono::milliseconds back;
    QuickWait(
        library::Store &store, std::chrono::milliseconds quick, std::chrono::milliseconds back)
        : store(store)
        , back(back)
    {
        store.setWriteWait(quick);
    }
    ~QuickWait() { store.setWriteWait(back); }
    QuickWait(const QuickWait &) = delete;
    QuickWait &operator=(const QuickWait &) = delete;
};

}

ScanReport Library::applyScan(const ScanFindings &findings, const ScanOptions &options)
{
    ScanReport report;
    // L-SCAN: an invalid "now" or an unknown category does nothing.
    if (!options.now.isValid() || !categories().contains(options.category))
        return report;

    // L-WAIT, L-FAILED: the storing step takes the write lock first, and waits for it. A scan
    // that cannot begin, or cannot commit, stores nothing: its report names no track and says
    // why, `failed` goes out once and no change signal does.
    std::optional<QuickWait> quick;
    if (options.nobodyWaits)
        quick.emplace(d->store, d->quickWait, d->writeWait);
    // L-READFAIL: a look the storing could not make refuses it too; its words are passed in.
    const auto refuse = [this, &quick, &findings](const QString &words = QString()) {
        const QString why = !words.isEmpty() ? words
            : d->store.lastError().isEmpty() ? QStringLiteral("the database refused the change")
                                             : d->store.lastError();
        d->store.rollbackBatch();
        quick.reset(); // back to the write wait before the signal goes out
        ScanReport refused;
        refused.refused = why;
        // N4: the files the sweep moved and removed have moved already; a refused storing says so.
        refused.setAsidePutBack = findings.setAsidePutBack;
        refused.setAsideKept = findings.setAsideKept;
        refused.leftoversRemoved = findings.leftoversRemoved;
        refused.setAsideUnchecked = findings.setAsideUnchecked;
        refused.leftoversUnchecked = findings.leftoversUnchecked;
        refused.setAsideNotPutBack = findings.setAsideNotPutBack;
        emit failed(why);
        return refused;
    };
    if (!d->store.beginBatch())
        return refuse();
    // L-DELETED: every storing removes the old deleted rows, with the scan's time, in its own
    // change: a refusal here refuses the storing.
    QString expireWords;
    if (expireDeletedRows(d->store, options.now, &expireWords) < 0)
        return refuse(expireWords);

    // L-PARTS: a finding is acted on only while the library still holds the
    // track as it was when it was looked at. The four values are asked for by
    // id, once, for the ids in `judged` that a finding names: one light query
    // that reads no track and not the rest of the library. L-WAIT: this is the
    // last look, and it is taken with the lock held, so no other program can
    // change a track between the look and the storing.
    QSet<qint64> named;
    for (const qint64 id : findings.found)
        named.insert(id);
    for (const ScanFindings::Reread &again : findings.reread)
        named.insert(again.id);
    for (const qint64 id : findings.nowMissing)
        named.insert(id);
    for (const ScanFindings::MaybeMoved &maybe : findings.maybeMoved) {
        for (const qint64 id : maybe.rows)
            named.insert(id);
    }
    QList<qint64> toAsk;
    for (const qint64 id : std::as_const(named)) {
        if (findings.judged.contains(id))
            toAsk.append(id);
    }
    const auto heldRead = d->store.readHeldById(toAsk);
    if (heldRead.failed())
        return refuse(heldRead.words());
    const QHash<qint64, ScanFindings::Judged> &held = heldRead.value();
    QSet<qint64> passed;
    int heldByNow = 0; // L-LOOKIN: files looked at as new that the library holds by now
    auto stillFits = [&findings, &held, &passed](qint64 id) {
        const auto was = findings.judged.constFind(id);
        if (was == findings.judged.cend())
            return true; // no entry: acted on as before
        const auto now = held.constFind(id);
        const bool fits = now != held.cend() && now->path == was->path
            && now->sizeBytes == was->sizeBytes && now->modified == was->modified
            && now->missing == was->missing;
        if (!fits)
            passed.insert(id);
        return fits;
    };

    // L-SCAN: a track that was marked missing and whose file is there is
    // found. L-MISSING keeps its tags, its statistics and its id.
    for (const qint64 id : findings.found) {
        if (stillFits(id) && d->store.setMissing(id, false))
            report.found.append(id);
        else if (!d->store.lastError().isEmpty())
            return refuse(); // L-FAILED: a refused write ends the storing
    }
    // L-DELETED: the tracks brought back, in the order their files were met.
    QList<qint64> broughtBack;
    // L-PARTS: a file the library holds by now is left alone.
    for (const LibraryTrack &reading : findings.fresh) {
        const QString clean = QDir::cleanPath(reading.path);
        const auto holder = d->store.readByPath(clean);
        if (holder.failed())
            return refuse(holder.words());
        if (holder.value()) {
            ++heldByNow;
            continue;
        }
        // L-DELETED: a file at the path of a deleted track is that track's: it comes back, read
        // again, with its id, its section, its date added and its statistics.
        const auto deletedAt = d->store.readDeletedIdAt(clean);
        if (deletedAt.failed())
            return refuse(deletedAt.words());
        if (const qint64 row = deletedAt.value(); row > 0) {
            if (d->store.restoreDeleted(row, reading))
                broughtBack.append(row);
            else if (!d->store.lastError().isEmpty())
                return refuse();
            continue;
        }
        LibraryTrack track = reading;
        track.category = options.category;
        track.dateAdded = options.now;
        const qint64 id = d->store.insert(track);
        if (id > 0)
            report.added.append(id);
        else if (!d->store.lastError().isEmpty())
            return refuse();
    }
    // L-SCAN: a known file that differs is read again. Its id, category, date
    // added and statistics stay, which is what updateReading leaves. One that
    // was marked missing is found, and is not also updated.
    // L-SCAN, the reader's number: one read again for the number alone, not marked missing, that
    // reads as the library holds it is stored (so its number is) and is `unchanged`: not
    // `updated`, and no signal names it.
    int rereadUnchanged = 0;
    for (const ScanFindings::Reread &again : findings.reread) {
        if (!stillFits(again.id)) {
            if (!d->store.lastError().isEmpty())
                return refuse();
            continue;
        }
        bool asHeld = false;
        if (again.onlyTheReader && !again.wasMissing) {
            const auto heldNow = d->store.readById(again.id);
            if (heldNow.failed())
                return refuse(heldNow.words());
            const std::optional<LibraryTrack> &held = heldNow.value();
            asHeld = held && held->tags.fields == again.reading.tags.fields
                && held->pictureCount == again.reading.pictureCount
                && sameSound(held->tags.audio, again.reading.tags.audio);
        }
        if (d->store.updateReading(again.id, again.reading) && !again.wasMissing) {
            if (asHeld)
                ++rereadUnchanged;
            else
                report.updated.append(again.id);
        } else if (!d->store.lastError().isEmpty()) {
            return refuse();
        }
    }
    // L-FOLLOW: a row is a held-back file's own when the library still holds it as it was looked
    // at and its stored reading is the file's. A file with exactly one own row that no other
    // held-back file has as its own takes the row over; every other held-back file is a new
    // track, after the fresh ones.
    const qsizetype heldCount = findings.maybeMoved.size();
    QList<QList<qint64>> own(heldCount);
    QHash<qint64, int> claimed;
    // L-DELETED: a held-back file at the path of a deleted track is that track's. It is brought
    // back below, and claims no row: a deleted track is not followed.
    QList<qint64> deletedHere(heldCount, 0);
    for (qsizetype i = 0; i < heldCount; ++i) {
        const auto deletedAt
            = d->store.readDeletedIdAt(libraryPath(findings.maybeMoved.at(i).reading.path));
        if (deletedAt.failed())
            return refuse(deletedAt.words());
        deletedHere[i] = deletedAt.value();
    }
    for (qsizetype i = 0; i < heldCount; ++i) {
        if (deletedHere.at(i) > 0)
            continue;
        const ScanFindings::MaybeMoved &maybe = findings.maybeMoved.at(i);
        for (const qint64 row : maybe.rows) {
            if (!findings.judged.contains(row) || !stillFits(row))
                continue;
            // L-FOLLOW: a row at whose path a file is by now is not the file's own, and is never
            // moved away from a file that is there.
            if (QFileInfo::exists(findings.judged.value(row).path))
                continue;
            const auto storedRead = d->store.readById(row);
            if (storedRead.failed())
                return refuse(storedRead.words());
            const std::optional<LibraryTrack> &stored = storedRead.value();
            if (stored && stored->tags.fields == maybe.reading.tags.fields
                && stored->pictureCount == maybe.reading.pictureCount
                && sameSound(stored->tags.audio, maybe.reading.tags.audio)) {
                own[i].append(row);
                ++claimed[row];
            }
        }
    }
    QHash<QString, QString> moves;
    for (qsizetype i = 0; i < heldCount; ++i) {
        const LibraryTrack &reading = findings.maybeMoved.at(i).reading;
        // L-PARTS: a file the library holds by now is left alone.
        const auto holder = d->store.readByPath(libraryPath(reading.path));
        if (holder.failed())
            return refuse(holder.words());
        if (holder.value()) {
            ++heldByNow;
            continue;
        }
        if (deletedHere.at(i) > 0) {
            if (d->store.restoreDeleted(deletedHere.at(i), reading))
                broughtBack.append(deletedHere.at(i));
            else if (!d->store.lastError().isEmpty())
                return refuse();
            continue;
        }
        if (own[i].size() == 1 && claimed.value(own[i].first()) == 1) {
            const qint64 row = own[i].first();
            const QString newPath = libraryPath(reading.path);
            if (d->store.setPath(row, newPath, false)) {
                report.followed.append(row);
                report.found.removeAll(row); // in no other list of the report
                moves.insert(findings.judged.value(row).path, newPath);
                continue;
            }
            return refuse(); // L-FAILED: a refused write ends the storing
        }
        LibraryTrack track = reading;
        track.category = options.category;
        track.dateAdded = options.now;
        const qint64 id = d->store.insert(track);
        if (id > 0)
            report.added.append(id);
        else if (!d->store.lastError().isEmpty())
            return refuse();
    }
    for (const qint64 id : findings.nowMissing) {
        // L-FOLLOW: a row that was followed is not marked missing afterwards.
        if (report.followed.contains(id))
            continue;
        if (stillFits(id) && d->store.setMissing(id, true))
            report.nowMissing.append(id);
        else if (!d->store.lastError().isEmpty())
            return refuse();
    }
    // L-DELETED: brought back, they are in `found` after the missing tracks found; every view had
    // let them go, so `tracksAdded` names them, after the new tracks, and `tracksUpdated` does not.
    const QList<qint64> changed
        = report.found + report.updated + report.followed + report.nowMissing;
    report.found += broughtBack;
    report.unchanged = findings.unchanged + rereadUnchanged;
    report.notAudio = findings.notAudio;
    report.unreadableNames = findings.unreadableNames;
    report.unreadableIn = findings.unreadableIn;
    report.cancelled = findings.cancelled;
    report.passedOver = int(passed.size()) + heldByNow;
    report.cannotLookIn = findings.cannotLookIn;
    report.unplugged = findings.unplugged;
    report.setAsidePutBack = findings.setAsidePutBack;
    report.setAsideKept = findings.setAsideKept;
    report.leftoversRemoved = findings.leftoversRemoved;
    report.setAsideUnchecked = findings.setAsideUnchecked;
    report.leftoversUnchecked = findings.leftoversUnchecked;
    report.setAsideNotPutBack = findings.setAsideNotPutBack;
    if (!d->store.commitBatch())
        return refuse(); // nothing was stored, so nothing is announced
    quick.reset(); // back to the write wait before any signal goes out

    // L-SIGNALS: at most one signal of each kind, after the changes are
    // stored: one for what was added, one for everything else that changed
    // about a track, in the order found, updated, gone missing.
    if (const QList<qint64> appeared = report.added + broughtBack; !appeared.isEmpty())
        emit tracksAdded(appeared);
    if (!changed.isEmpty())
        emit tracksUpdated(changed);
    // L-FOLLOW, L-MOVED: after tracksUpdated, one move for the rows followed.
    if (!moves.isEmpty())
        emit pathsMoved(moves);
    return report;
}

ScanReport Library::scan(const QStringList &folders, const ScanOptions &options)
{
    // L-SCAN: a scan with an invalid "now" or an unknown category does nothing,
    // and looks at no file.
    if (!options.now.isValid() || !categories().contains(options.category))
        return ScanReport { };

    // L-PARTS: a scan is the two steps, the looking and then the storing.
    ScanFindOptions find;
    find.progress = options.progress;
    find.emptyMeansGone = options.emptyMeansGone;
    find.sweep = !options.nobodyWaits; // L-SETASIDE
    // L-READFAIL 4: what the library knows cannot be read, so no file is looked at.
    const LibraryRead<ScanKnown> known = readScanKnown();
    if (known.failed()) {
        ScanReport refused;
        refused.refused = known.words();
        refused.startUnread = true; // L-READFAIL 4
        return refused;
    }
    return applyScan(findForScan(folders, known.value(), find), options);
}

qint64 Library::addFile(const QString &path, const QString &category, const QDateTime &now)
{
    // L-ADD: an unknown category, an invalid "now", a file that is not there
    // and a file that is not audio all answer 0 and store nothing.
    if (!now.isValid() || !categories().contains(category))
        return 0;
    const QString clean = libraryPath(path);
    const auto knownRead = d->store.readByPath(clean);
    if (knownRead.failed()) {
        emit failed(knownRead.words()); // L-READFAIL
        return 0;
    }
    const std::optional<LibraryTrack> &known = knownRead.value();
    if (known)
        return known->id; // L-ADD: the file is in already; nothing changes
    if (!QFileInfo::exists(clean))
        return 0;
    LibraryTrack track;
    if (!readAsTrack(clean, &track))
        return 0;
    // L-DELETED: the file of a deleted track brings that track back, as it was: the section given
    // is not used. No second row is made for the path.
    const auto deletedAt = d->store.readDeletedIdAt(clean);
    if (deletedAt.failed()) {
        emit failed(deletedAt.words()); // L-READFAIL
        return 0;
    }
    if (const qint64 row = deletedAt.value(); row > 0) {
        if (!d->store.restoreDeleted(row, track)) {
            if (const QString why = d->store.lastError(); !why.isEmpty())
                emit failed(why); // L-FAILED
            return 0;
        }
        emit tracksAdded(QList<qint64> { row });
        return row;
    }
    track.category = category;
    track.dateAdded = now;
    const qint64 id = d->store.insert(track);
    if (id <= 0) {
        // L-FAILED: the store's words are asked for only here, right after its failed call.
        if (const QString why = d->store.lastError(); !why.isEmpty())
            emit failed(why);
        return 0;
    }
    // L-SIGNALS: one signal, after the change is stored.
    emit tracksAdded(QList<qint64> { id });
    return id;
}

} // namespace linuxbee
