#pragma once
#include <QByteArray>
#include <QString>

// O-REPLACED: the text of a trash record, with its Path changed to the target's folder. A pure
// function, private to the organiser and its tests.
namespace linuxbee::organise {

// Only the Path line is changed. The waiting folder `waitingName` is taken out of it where it
// leads the path (a trash at the top of a disk writes the path from there: Trash F3) or where it
// is a whole folder inside it. Every other line, and the record's last newline, is as it was.
QByteArray recordWithTargetPath(const QByteArray &record, const QByteArray &waitingName);

// O-RECORD: rewrites the record of the file at `inTrash` (a path in a trash's `files`) with
// recordWithTargetPath. False, with the record as it was and nothing else left in `info`, when it
// cannot be read, when nothing would change (no Path line, or no waiting folder before the name),
// or when writing fails.
bool rewriteRecordPath(const QString &inTrash, const QString &waitingName);

}
