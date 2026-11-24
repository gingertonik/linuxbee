#pragma once
#include <QByteArray>

// O-REPLACED: the text of a trash record, with its Path changed to the target's folder. A pure
// function, private to the organiser and its tests.
namespace linuxbee::organise {

// Only the Path line is changed. The waiting folder `waitingName` is taken out of it where it
// leads the path (a trash at the top of a disk writes the path from there: Trash F3) or where it
// is a whole folder inside it. Every other line, and the record's last newline, is as it was.
QByteArray recordWithTargetPath(const QByteArray &record, const QByteArray &waitingName);

}
