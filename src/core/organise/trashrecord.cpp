#include "trashrecord.h"

// O-REPLACED (fix-h2b): the Path line of a trash record, without the folder the replaced file
// waited in.
namespace linuxbee::organise {

QByteArray recordWithTargetPath(const QByteArray &record, const QByteArray &waitingName)
{
    const QByteArray key = QByteArrayLiteral("Path=");
    const QByteArray folder = waitingName + '/';
    qsizetype start = 0;
    while (start < record.size()) {
        qsizetype end = record.indexOf('\n', start);
        if (end < 0)
            end = record.size();
        if (record.mid(start, key.size()) == key) {
            // Only this line is changed: the value after `Path=`, up to the line's end.
            const qsizetype valueAt = start + key.size();
            QByteArray value = record.mid(valueAt, end - valueAt);
            // A trash at the top of a disk writes the path from there (Trash F3): the waiting
            // folder leads the path. Elsewhere it is a whole folder inside it.
            if (value.startsWith(folder))
                value.remove(0, folder.size());
            value.replace('/' + folder, QByteArrayLiteral("/"));
            return record.left(valueAt) + value + record.mid(end);
        }
        start = end + 1;
    }
    return record;
}


// TO BE BUILT (fix-h2a2b): execute.cpp's recordTargetPath, moved here.
bool rewriteRecordPath(const QString &inTrash, const QString &waitingName)
{
    Q_UNUSED(inTrash);
    Q_UNUSED(waitingName);
    return false;
}

}
