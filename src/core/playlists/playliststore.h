#pragma once
#include <QHash>
#include <QIODevice>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

#include "files/names.h"

// The user's own playlists: one .m3u8 file each, in a folder, with
// sub-folders as playlist folders. Contract: docs/spec/playlists.md (Y-STORE).
namespace linuxbee {

struct PlaylistInfo {
    QString id; // path below the store's folder, without extension: "Rock/Favourites"
    QString name; // "Favourites"
    QString folder; // "Rock"; empty at the top

    bool operator==(const PlaylistInfo &other) const = default;
};

class PlaylistStore : public QObject {
    Q_OBJECT
public:
    explicit PlaylistStore(const QString &folder, QObject *parent = nullptr);

    QString folder() const;
    QList<PlaylistInfo> playlists() const; // ascending by id, case ignored
    QStringList folders() const; // every sub-folder, ascending, case ignored
    bool exists(const QString &id) const;
    // Y-LEFTOVERS (fix-h2a2c): removes the half-made spares a kill left; the paths, ascending.
    // fix-h2a2f: `unchecked`, when given, gets the spares it could not check, ascending.
    // fix-u2b: `notRemoved`, when given, gets the spares whose removal was refused, ascending.
    QStringList removeLeftovers(
        QStringList *unchecked = nullptr, QList<NotRemovedFile> *notRemoved = nullptr);

    // Each returns the new id, or an empty text with *error set.
    QString create(const QString &name, const QString &inFolder = { }, QString *error = nullptr);
    QString rename(const QString &id, const QString &newName, QString *error = nullptr);
    QString moveToFolder(const QString &id, const QString &newFolder, QString *error = nullptr);
    bool remove(const QString &id);
    bool createFolder(const QString &folder, QString *error = nullptr);

    QStringList tracks(const QString &id) const; // absolute paths, in order
    // Y-EDIT: empty when the playlist's entries can be changed, otherwise why not.
    QString editProblem(const QString &id) const;
    bool setTracks(const QString &id, const QStringList &paths);
    // Returns how many were added. Without allowDuplicates, a path the
    // playlist has already (or that appears twice in `paths`) is skipped.
    int append(const QString &id, const QStringList &paths, bool allowDuplicates = false);
    // Removes the entries at these positions. Returns how many were removed.
    int removeAt(const QString &id, const QList<int> &positions);
    // Moves the entry at `from` so that it ends up at position `to`.
    bool moveTrack(const QString &id, int from, int to);
    // Y-RELINK: returns how many playlists were written.
    int relink(const QHash<QString, QString> &oldToNew);
    // Y-RELINK: the ids of the playlists the last relink could not read whole or could not
    // write, in the order of playlists().
    QStringList relinkPassedOver() const { return m_passedOver; }

    // Y-EDIT, one read: how a playlist file is opened for reading. It answers a device that is open
    // for reading, or nothing when the file cannot be opened. None given: the file itself. For the
    // test, which hands in a device whose reads fail.
    using FileOpener = std::function<std::unique_ptr<QIODevice>(const QString &path)>;
    void setFileOpener(FileOpener opener);

    // Y-SAME: why the last append, removeAt, moveTrack or setTracks did nothing. Empty when it
    // wrote, or had nothing to do.
    QString lastEditProblem() const { return m_editProblem; }
    // Y-SAME: called with the playlist file's path when its new bytes are written beside it and
    // it is not yet replaced. For the test, which is the other program there; the program sets
    // none.
    using BeforeReplace = std::function<void(const QString &path)>;
    void setBeforeReplace(BeforeReplace hook) { m_beforeReplace = std::move(hook); }
    // Y-SAME, step 3: the six characters of the next spare name. For the test, which hands out
    // a name that is taken; the program sets none, and the store draws them by chance.
    using SpareNames = std::function<QString()>;
    void setSpareNames(SpareNames names) { m_spareNames = std::move(names); }

    // Y-NAME: empty when the name can be used, otherwise what is wrong.
    static QString validateName(const QString &name);

signals:
    void listChanged(); // a playlist or folder was created, renamed, moved or removed
    void tracksChanged(const QString &id);

private:
    QString m_folder;
    FileOpener m_opener;
    QStringList m_passedOver;
    QString m_editProblem;
    BeforeReplace m_beforeReplace;
    SpareNames m_spareNames;
};

}
