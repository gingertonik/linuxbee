#include "trashrecord.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryFile>

#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "files/names.h"

// O-REPLACED (fix-h2b): the Path line of a trash record, without the folder the replaced file
// waited in. O-RECORD (fix-h2a2b): only the last folder; the spare is held; info is flushed.
namespace linuxbee::organise {

QByteArray recordWithTargetPath(const QByteArray &record, const QByteArray &waitingName)
{
    const QByteArray key = QByteArrayLiteral("Path=");
    qsizetype start = 0;
    while (start < record.size()) {
        qsizetype end = record.indexOf('\n', start);
        if (end < 0)
            end = record.size();
        if (record.mid(start, key.size()) == key) {
            // Only this line is changed: the value after `Path=`, up to the line's end.
            const qsizetype valueAt = start + key.size();
            QByteArray value = record.mid(valueAt, end - valueAt);
            // Only the last folder before the name is the waiting folder; one of the same name
            // higher up is the target's own. A trash at the top of a disk writes the path from
            // there, so the folder may lead the path.
            const qsizetype lastSlash = value.lastIndexOf('/');
            if (lastSlash >= 0) {
                const qsizetype before = value.lastIndexOf('/', lastSlash - 1);
                const qsizetype folderAt = lastSlash > 0 ? before + 1 : 0;
                if (value.mid(folderAt, lastSlash - folderAt) == waitingName)
                    value.remove(folderAt, lastSlash + 1 - folderAt);
            }
            return record.left(valueAt) + value + record.mid(end);
        }
        start = end + 1;
    }
    return record;
}

// O-RECORD: the old recordTargetPath of execute.cpp. The new text goes under a short spare name in
// `info` (it does not end in .trashinfo, so no trash tool reads it), is written, checked, flushed
// and fsync'd, and then renamed over the record, the spare held (flock) from its making through
// the rename: a kill or a full disk leaves the old record, never an empty one. Not QSaveFile: its
// spare is the record's own name and an ending, and a record of a 245-byte name is 255 bytes
// already.
bool rewriteRecordPath(const QString &inTrash, const QString &waitingName)
{
    const QFileInfo trashed(inTrash);
    const QString infoFolder = trashed.dir().filePath(QStringLiteral("../info"));
    const QString record = infoFolder + QStringLiteral("/%1.trashinfo").arg(trashed.fileName());
    QFile file(record);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray text = file.readAll();
    const bool readWhole = file.error() == QFileDevice::NoError;
    file.close();
    if (!readWhole)
        return false;
    const QByteArray changed = recordWithTargetPath(text, waitingName.toUtf8());
    if (changed == text)
        return false; // no Path line, or no waiting folder before the name: left as it is
    QTemporaryFile spare(infoFolder + QStringLiteral("/.lbrec-XXXXXX"));
    if (!spare.open())
        return false;
    // The hold: refused as held is a no; any other failure goes on (NM-SCRATCH-HOLD).
    if (scratchIo().flock(spare.handle(), LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK)
        return false;
    // The record's own permissions, not the spare's 0600.
    spare.setPermissions(QFile::permissions(record));
    if (spare.write(changed) != changed.size() || !spare.flush() || ::fsync(spare.handle()) != 0)
        return false; // the spare is removed with the object
    const QString spareName = spare.fileName();
    // Kept open, and held, through the rename.
    if (::rename(QFile::encodeName(spareName).constData(), QFile::encodeName(record).constData())
        != 0) {
        return false; // the spare this call made is removed with the object
    }
    spare.setAutoRemove(false); // the name is the record's now
    const int dir
        = ::open(QFile::encodeName(infoFolder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        ::fsync(dir); // a power cut does not bring the old record back
        ::close(dir);
    }
    return true;
}

}
