#pragma once
#include <QList>
#include <QString>
#include <QStringList>

#include "files/names.h"
#include "library/library.h"

namespace linuxbee {

class PlaylistStore;

// L-OPEN-LEFTOVERS, Y-LEFTOVERS (fix-u2b): what the two sweeps of the application's start left
// and removed, each list ascending.
struct StartLeftovers {
    QStringList removedBesideLibrary;
    QStringList removedAmongPlaylists;
    QStringList uncheckedBesideLibrary;
    QStringList uncheckedAmongPlaylists;
    QList<NotRemovedFile> notRemovedBesideLibrary;
    QList<NotRemovedFile> notRemovedAmongPlaylists;
};

// The library's opening has swept already; this gathers its lists and sweeps the playlists
// (PlaylistStore::removeLeftovers), once.
StartLeftovers sweepAtStart(const Library &library, PlaylistStore &playlists);

// The library's part alone (the opening's three lists), as linuxbeectl says it: no playlist is
// swept (L-OPEN-LEFTOVERS, 2g-start-rows).
StartLeftovers libraryLeftovers(const Library &library);

// The status bar's start line for what the sweeps left and the step (L-OPEN-LEFTOVERS).
QString startLine(const SchemaStep &step, const StartLeftovers &left);

// The lines the application writes to standard error, each starting with `program` and `: ` or
// with two spaces (a path), in the order of L-OPEN-LEFTOVERS.
QStringList startLeftoverLines(const StartLeftovers &left, const QString &program);

}
