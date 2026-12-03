#include "library/startleftovers.h"

#include "playlists/playliststore.h"

namespace linuxbee {

StartLeftovers sweepAtStart(const Library &library, PlaylistStore &playlists)
{
    StartLeftovers left;
    left.removedBesideLibrary = library.leftoversAtOpening();
    left.uncheckedBesideLibrary = library.leftoversUncheckedAtOpening();
    left.notRemovedBesideLibrary = library.leftoversNotRemovedAtOpening();
    left.removedAmongPlaylists
        = playlists.removeLeftovers(&left.uncheckedAmongPlaylists, &left.notRemovedAmongPlaylists);
    return left;
}

// 2g-start-rows: the stub of the red commit; the fix replaces it.
StartLeftovers libraryLeftovers(const Library &)
{
    return StartLeftovers();
}

QString startLine(const SchemaStep &step, const StartLeftovers &left)
{
    const QString counted
        = startLine(step, left.removedBesideLibrary.size() + left.removedAmongPlaylists.size(),
            left.uncheckedBesideLibrary.size() + left.uncheckedAmongPlaylists.size());
    // What the two sweeps could not remove, counted together, comes last (fix-u2b).
    const qsizetype notRemoved
        = left.notRemovedBesideLibrary.size() + left.notRemovedAmongPlaylists.size();
    if (notRemoved == 0)
        return counted;
    if (counted.isEmpty()) {
        return notRemoved == 1
            ? QStringLiteral("1 half-made file linuxBee had left could not be removed (left "
                             "where it is)")
            : QStringLiteral("%1 half-made files linuxBee had left could not be removed (left "
                             "where they are)")
                  .arg(notRemoved);
    }
    return counted
        + (notRemoved == 1 ? QStringLiteral("; 1 more could not be removed (left where it is)")
                           : QStringLiteral("; %1 more could not be removed (left where they are)")
                                 .arg(notRemoved));
}

QStringList startLeftoverLines(const StartLeftovers &left, const QString &program)
{
    QStringList lines;
    const auto removed = [&](const QStringList &paths, const QString &where) {
        if (paths.isEmpty())
            return;
        lines << (paths.size() == 1
                ? QStringLiteral("%1: removed 1 half-made file linuxBee had left %2:")
                      .arg(program, where)
                : QStringLiteral("%1: removed %2 half-made files linuxBee had left %3:")
                      .arg(program)
                      .arg(paths.size())
                      .arg(where));
        for (const QString &path : paths)
            lines << QStringLiteral("  ") + path;
    };
    const auto unchecked = [&](const QStringList &paths, const QString &where) {
        if (paths.isEmpty())
            return;
        lines << (paths.size() == 1
                ? QStringLiteral("%1: could not check 1 half-made file linuxBee had left %2, so it "
                                 "is left where it is:")
                      .arg(program, where)
                : QStringLiteral("%1: could not check %2 half-made files linuxBee had left %3, so "
                                 "they are left where they are:")
                      .arg(program)
                      .arg(paths.size())
                      .arg(where));
        for (const QString &path : paths)
            lines << QStringLiteral("  ") + path;
    };
    const auto notRemovedLines = [&](const QList<NotRemovedFile> &files, const QString &where) {
        if (files.isEmpty())
            return;
        lines << (files.size() == 1
                ? QStringLiteral("%1: could not remove 1 half-made file linuxBee had left %2, so "
                                 "it is left where it is:")
                      .arg(program, where)
                : QStringLiteral("%1: could not remove %2 half-made files linuxBee had left %3, "
                                 "so they are left where they are:")
                      .arg(program)
                      .arg(files.size())
                      .arg(where));
        for (const NotRemovedFile &file : files)
            lines << QStringLiteral("  ") + file.path + QStringLiteral(" (") + file.why
                    + QLatin1Char(')');
    };
    const QString beside = QStringLiteral("beside the library");
    const QString among = QStringLiteral("among the playlists");
    removed(left.removedBesideLibrary, beside);
    removed(left.removedAmongPlaylists, among);
    unchecked(left.uncheckedBesideLibrary, beside);
    unchecked(left.uncheckedAmongPlaylists, among);
    notRemovedLines(left.notRemovedBesideLibrary, beside);
    notRemovedLines(left.notRemovedAmongPlaylists, among);
    return lines;
}

}
