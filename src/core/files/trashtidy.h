#pragma once
#include <QString>
#include <QStringList>

// FD-TIDY: tidying the trash before files are sent to it. Contract: docs/spec/delete-files.md.
// Nothing here removes a file; the only thing removed is a record in a trash's `info` folder whose
// file is not there and which is older than the age.
namespace linuxbee {

struct TrashTidy {
    int removedRecords = 0; // records with no file, old enough, taken away
    QStringList noRecord; // paths in a trash's `files` that have no record; untouched
    QStringList emptyRecord; // paths of files whose record is empty; both untouched
    // FD-TIDY-SPARE (fix-h2a2b): the half-made records (`.lbrec-`) removed from `info`, ascending.
    QStringList removedSpares;
};

// Tidies each trash the regular files given would go to: the data folder's own when the file is on
// its disk, else the file's disk's `.Trash/UID` and `.Trash-UID`. Nothing else is looked in. What
// it tidies: a record with no file, and a half-made record (`.lbrec-`) in `info`, each when old
// enough and not held; files with no record, or with an empty record, are only named. No file is
// removed. No regular file given means nothing is done. `LINUXBEE_LEFTOVER_AGE` (seconds) names
// another age, for the tests.
TrashTidy tidyTrashesFor(const QStringList &paths);

// FD-TIDY, FD-TIDY-ROOT: tidies the data folder's trash `home` and the two trashes at the top `top`
// of a disk (an empty `top`: none), as tidyTrashesFor does once it has chosen them. For the tests.
TrashTidy tidyTrashesAt(const QString &home, const QString &top);

// The trashes a file in `folder` can go to: `trash` (the data folder's), and the two on the file's
// own disk, whichever the desktop library picks. Shared with trash.cpp.
QStringList trashesFor(const QString &folder, const QString &trash);

}
