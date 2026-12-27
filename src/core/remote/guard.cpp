#include "remote/guard.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>

#include <climits>
#include <cstdlib>
#include <unistd.h>

namespace linuxbee::remote {

namespace {

// RM-KEPT: an absolute clean path inside `kept/<64 lowercase hex digits>/files`, or that folder.
bool inKeptPlace(const QString &clean)
{
    static const QRegularExpression place(QStringLiteral("/kept/[0-9a-f]{64}/files(?=/|\\z)"));
    return place.match(clean).hasMatch();
}

// A relative path is a path from the working folder, as the system takes it.
QString fromWorkingFolder(const QString &path)
{
    return path.startsWith(QLatin1Char('/')) ? path : QDir::currentPath() + QLatin1Char('/') + path;
}

// Where an absolute path leads, as the system resolves it: every link, and a `..` after a link.
// What is not there is kept as written below the deepest part that is; a link to what is not there
// yet is followed to where it points, since a write through it lands there.
QString leadsTo(const QString &path, int links = 0)
{
    QString there = path;
    QString rest;
    while (there.size() > 1) {
        const QByteArray name = QFile::encodeName(there);
        if (char *real = ::realpath(name.constData(), nullptr)) {
            const QString led = QFile::decodeName(real);
            std::free(real);
            return led + rest;
        }
        char text[PATH_MAX];
        const ssize_t length = ::readlink(name.constData(), text, sizeof text);
        const qsizetype slash = there.lastIndexOf(QLatin1Char('/'));
        if (length > 0 && links < 40) {
            QString target = QFile::decodeName(QByteArray(text, length));
            if (!target.startsWith(QLatin1Char('/')))
                target.prepend(there.left(slash + 1));
            return leadsTo(target + rest, links + 1);
        }
        rest.prepend(there.mid(slash));
        there.truncate(slash);
    }
    return path;
}

}

QString guardWords()
{
    return QStringLiteral(
        "Tracks on Navidrome cannot be changed here: their files are on the server.");
}

bool isKeptCopy(const QString &path)
{
    return !path.isEmpty() && inKeptPlace(QDir::cleanPath(fromWorkingFolder(path)));
}

bool leadsToKeptCopy(const QString &path)
{
    return !path.isEmpty() && inKeptPlace(QDir::cleanPath(leadsTo(fromWorkingFolder(path))));
}

bool liesInKeptCopies(const QString &path)
{
    if (path.isEmpty())
        return false;
    QString whole = fromWorkingFolder(path);
    while (whole.size() > 1 && whole.endsWith(QLatin1Char('/')))
        whole.chop(1);
    const qsizetype slash = whole.lastIndexOf(QLatin1Char('/'));
    const QString name = whole.mid(slash + 1);
    // `.` and `..` are no names that are made or removed: the whole path is a folder
    if (name == QLatin1String(".") || name == QLatin1String(".."))
        return leadsToKeptCopy(whole);
    const QString folder = slash == 0 ? QStringLiteral("/") : whole.left(slash);
    return inKeptPlace(QDir::cleanPath(leadsTo(folder) + QLatin1Char('/') + name));
}

}
