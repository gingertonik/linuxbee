#include <QTextStream>

#include "command.h"
#include "files/trash.h"
#include "files/trashtidy.h"

namespace {

const char *const kUsage = "usage: linuxbeectl trash FILE...";

// FD-CLI: one line for each outcome, in order. Exit 0 when every file went to the trash, 3 when
// at least one did not, 2 for no file or for an option (there are none: a word that starts with a
// dash is a mistake, never a file name).
int runTrash(const QStringList &arguments)
{
    if (arguments.isEmpty())
        return linuxbee::cli::usageError(QLatin1String(kUsage));
    for (const QString &argument : arguments) {
        if (argument.startsWith(QLatin1Char('-')))
            return linuxbee::cli::usageError(QLatin1String(kUsage));
    }

    using Status = linuxbee::TrashOutcome::Status;
    QTextStream out(stdout);
    bool all = true;
    // FD-TIDY: the trashes are tidied first, and what was done is said after the outcomes.
    const linuxbee::TrashTidy tidy = linuxbee::tidyTrashesFor(arguments);
    for (const linuxbee::TrashOutcome &outcome : linuxbee::moveFilesToTrash(arguments)) {
        switch (outcome.status) {
        case Status::Trashed:
            out << QStringLiteral("trashed: %1 -> %2").arg(outcome.path, outcome.pathInTrash)
                << '\n';
            break;
        case Status::NotThere:
            all = false;
            out << QStringLiteral("not there: %1").arg(outcome.path) << '\n';
            break;
        case Status::Refused:
            all = false;
            out << QStringLiteral("refused: %1: %2").arg(outcome.path, outcome.reason) << '\n';
            break;
        case Status::Failed:
            all = false;
            out << QStringLiteral("failed: %1: %2").arg(outcome.path, outcome.reason) << '\n';
            break;
        }
    }
    if (tidy.removedRecords == 1)
        out << "removed 1 trash record with no file\n";
    else if (tidy.removedRecords > 1)
        out << QStringLiteral("removed %1 trash records with no file").arg(tidy.removedRecords)
            << '\n';
    const auto say = [&out](const QStringList &paths, const QString &one, const QString &many) {
        if (paths.isEmpty())
            return;
        out << (paths.size() == 1 ? one : many.arg(paths.size())) << '\n';
        for (const QString &path : paths)
            out << QStringLiteral("  ") << path << '\n';
    };
    say(tidy.noRecord, QStringLiteral("1 file in the trash has no record:"),
        QStringLiteral("%1 files in the trash have no record:"));
    say(tidy.emptyRecord, QStringLiteral("1 file in the trash has an empty record:"),
        QStringLiteral("%1 files in the trash have an empty record:"));
    say(tidy.removedSpares, QStringLiteral("removed 1 half-made trash record linuxBee had left:"),
        QStringLiteral("removed %1 half-made trash records linuxBee had left:"));
    out.flush();
    return all ? 0 : 3;
}

}

LINUXBEE_COMMAND(trash, "trash", "Move music files to the trash.", runTrash)
