#include "library/foldermonitor.h"
#include "library/foldermonitor_p.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

#include "remote/guard.h"

namespace linuxbee {

namespace {

// RM-KEPT: a folder of one server's copies, `kept/<64 lowercase hex digits>`, by the text.
bool isServersFolder(const QString &folder)
{
    static const QRegularExpression place(QStringLiteral("/kept/[0-9a-f]{64}\\z"));
    return place.match(folder).hasMatch();
}

// The same, or a folder that leads to one. It is not watched, since kept.db is written in it.
bool isUnwatched(const QString &folder)
{
    static const QRegularExpression hash(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    if (isServersFolder(folder))
        return true;
    const QFileInfo info(folder);
    // the drive is looked at only for a link, or for a name that could be such a folder
    return (info.isSymLink() || hash.match(info.fileName()).hasMatch())
        && isServersFolder(info.canonicalFilePath());
}

// Adds the folders below `folder` (not `folder` itself), depth first.
// Returns false when the limit stopped it before the end.
bool addBelow(const QString &folder, int limit, QStringList &listed, QSet<QString> &seen)
{
    const QFileInfoList children = QDir(folder).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
    for (const QFileInfo &child : children) {
        if (child.fileName().startsWith(QLatin1Char('.')))
            continue; // a hidden folder, and everything below it
        const QString sub = child.absoluteFilePath();
        // RM-KEPT: kept copies, and everything below them; a folder `files` is looked at where it
        // leads
        if (remote::isKeptCopy(sub)
            || (child.fileName() == QLatin1String("files") && remote::leadsToKeptCopy(sub)))
            continue;
        if (seen.contains(sub))
            continue; // a root: its own turn covers the folders below it
        const bool watched = !isUnwatched(sub);
        if (watched && listed.size() >= limit)
            return false;
        seen.insert(sub);
        if (watched)
            listed.append(sub);
        if (!addBelow(sub, limit, listed, seen))
            return false;
    }
    return true;
}

}

QStringList directoriesToWatch(const QStringList &roots, int limit, bool *limited)
{
    if (limited)
        *limited = false;

    QStringList rootFolders;
    for (const QString &root : roots) {
        if (root.trimmed().isEmpty())
            continue;
        const QString folder = cleanFolderPath(root);
        // RM-KEPT: not a folder of kept copies, nor a link to one
        if (remote::isKeptCopy(folder) || remote::leadsToKeptCopy(folder))
            continue;
        if (QFileInfo(folder).isDir() && !rootFolders.contains(folder))
            rootFolders.append(folder);
    }

    QStringList listed;
    QSet<QString> seen;
    bool cut = false;
    // Every root is taken before the folders below any root.
    for (const QString &root : rootFolders) {
        const bool watched = !isUnwatched(root);
        if (watched && listed.size() >= limit) {
            cut = true;
            break;
        }
        seen.insert(root);
        if (watched)
            listed.append(root);
    }
    if (!cut) {
        for (const QString &root : rootFolders) {
            if (!addBelow(root, limit, listed, seen)) {
                cut = true;
                break;
            }
        }
    }

    if (limited)
        *limited = cut;
    std::sort(listed.begin(), listed.end());
    return listed;
}

QStringList rootsFor(const QStringList &changedDirectories, const QStringList &roots)
{
    QStringList rootFolders;
    for (const QString &root : roots) {
        if (root.trimmed().isEmpty())
            continue;
        const QString folder = cleanFolderPath(root);
        if (!rootFolders.contains(folder))
            rootFolders.append(folder);
    }

    QStringList changed;
    for (const QString &folder : changedDirectories) {
        if (!folder.trimmed().isEmpty())
            changed.append(cleanFolderPath(folder));
    }

    QStringList result;
    for (const QString &root : rootFolders) {
        // "Inside" means equal, or starts with the root and a slash.
        const QString prefix = root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
        for (const QString &folder : changed) {
            if (folder == root || folder.startsWith(prefix)) {
                result.append(root);
                break;
            }
        }
    }
    return result;
}

FolderMonitor::Scanner libraryScanner(
    Library *library, const QString &category, std::function<QDateTime()> now)
{
    return [library, category, now](const QStringList &folders) {
        // Without a library or a clock there is nothing to scan into.
        if (!library || !now)
            return ScanReport { };
        ScanOptions options;
        options.category = category;
        options.now = now();
        // FM-LIBRARY, L-WAIT: nobody asked for this scan, so nobody waits for the library, and it
        // puts nothing back and removes nothing (N6 of H1's review).
        options.nobodyWaits = true;
        return library->scan(folders, options);
    };
}

}
