#include "command.h"

#include <QTextStream>

#include "remote/remote.h"
#include "remote/guard.h"

#include <algorithm>
#include <cstring>

namespace linuxbee::cli {

namespace {
// A function-local static, so it exists before any Registrar runs.
std::vector<Command> &registry()
{
    static std::vector<Command> all;
    return all;
}
}

void registerCommand(const Command &command)
{
    registry().push_back(command);
}

std::vector<Command> commands()
{
    std::vector<Command> sorted = registry();
    std::sort(sorted.begin(), sorted.end(),
        [](const Command &a, const Command &b) { return std::strcmp(a.name, b.name) < 0; });
    return sorted;
}

int usageError(const QString &message)
{
    QTextStream out(stderr);
    out << message << '\n';
    out.flush();
    return 2;
}

int refuseRemotePaths(const QStringList &arguments)
{
    for (const QString &argument : arguments) {
        // RM-GUARD (round 2): an option's value given in the same argument (--to=VALUE) is a path
        // too, so the text after the first '=' is asked as well as the argument.
        QStringList texts { argument };
        if (argument.startsWith(QLatin1Char('-'))) {
            const qsizetype equals = argument.indexOf(QLatin1Char('='));
            if (equals >= 0)
                texts.append(argument.mid(equals + 1));
        }
        for (const QString &text : std::as_const(texts)) {
            if (!remote::claimsRemote(text) && !remote::leadsToKeptCopy(text))
                continue;
            QTextStream err(stderr);
            if (remote::isRemote(text)) {
                err << QStringLiteral(
                    "%1 is a track on Navidrome; linuxbeectl works on files on this "
                    "computer.")
                           .arg(text)
                    << '\n';
            } else {
                err << QStringLiteral(
                    "%1 names Navidrome, not a file; linuxbeectl works on files on "
                    "this computer.")
                           .arg(text)
                    << '\n';
            }
            err.flush();
            return 3;
        }
    }
    return 0;
}

}
