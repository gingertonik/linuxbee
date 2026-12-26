#include "remote/guard.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>

#include <cstdlib>

namespace linuxbee::remote {

namespace {

// RM-KEPT: an absolute clean path inside `kept/<64 lowercase hex digits>/files`, or that folder.
bool inKeptPlace(const QString &clean)
{
    static const QRegularExpression place(QStringLiteral("/kept/[0-9a-f]{64}/files(?=/|\\z)"));
    return place.match(clean).hasMatch();
}

// Where a folder leads, as the system resolves it (a link, and a `..` after a link). What is not
// there is kept as written below the deepest part that is.
QString leadsTo(const QString &folder)
{
    QString there = folder;
    QString rest;
    while (there.size() > 1) {
        if (char *real = ::realpath(QFile::encodeName(there).constData(), nullptr)) {
            const QString led = QFile::decodeName(real);
            std::free(real);
            return led + rest;
        }
        const qsizetype slash = there.lastIndexOf(QLatin1Char('/'));
        rest.prepend(there.mid(slash));
        there.truncate(slash);
    }
    return folder;
}

// RM-KEPT: a folder `files` reached through a link is judged by where it leads. The drive is looked
// at only for a text that holds `/files` as a name.
bool leadsIntoKeptPlace(const QString &path)
{
    const QLatin1String name("/files");
    for (qsizetype at = path.indexOf(name); at >= 0; at = path.indexOf(name, at + 1)) {
        const qsizetype end = at + name.size();
        if (end < path.size() && path.at(end) != QLatin1Char('/'))
            continue;
        if (inKeptPlace(QDir::cleanPath(leadsTo(path.left(end)) + path.mid(end))))
            return true;
    }
    return false;
}

}

QString guardWords()
{
    return QStringLiteral(
        "Tracks on Navidrome cannot be changed here: their files are on the server.");
}

bool isKeptCopy(const QString &path)
{
    if (path.isEmpty())
        return false;
    // a relative path is a path from the working folder, as the system takes it
    const QString whole
        = path.startsWith(QLatin1Char('/')) ? path : QDir::currentPath() + QLatin1Char('/') + path;
    const QString clean = QDir::cleanPath(whole);
    if (inKeptPlace(clean) || leadsIntoKeptPlace(clean))
        return true;
    // as written too: the system takes a `..` after a link from where the link leads
    return whole != clean && leadsIntoKeptPlace(whole);
}

}
