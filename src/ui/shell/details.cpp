#include "shell/details.h"

#include "library/library.h"
#include "library/setaside.h"
#include "library/startleftovers.h"

#include <QCoreApplication>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QList>
#include <QScreen>
#include <QToolTip>

#include <algorithm>

namespace linuxbee::ui {

namespace {

constexpr qsizetype kListed = 20; // a part names at most this many paths
constexpr int kMostLines = 40; // lines in all, on a screen tall enough
constexpr int kLeastLines = 5;
constexpr int kRoomKept = 100; // px of the screen's height left to the rest of the desktop

QString say(const char *text)
{
    return QCoreApplication::translate("linuxbee::ui::LibraryShell", text);
}

// One path line, as it is said after its two spaces: a path with a tail kept whole (a reason in
// brackets), or a path with a second path beside it.
struct Entry {
    QString path;
    QString tail; // ` (REASON)`, or empty
    QString beside; // the second path of ` (beside PATH)`, or empty
    bool hasBeside = false;
};

struct Part {
    QString heading;
    QList<Entry> entries;
};

// SH-SCAN-DETAILS (fix-u2c): a path line fitted to W, its tail kept whole.
QString fitEntry(const Entry &entry, const QFontMetrics &metrics, int width)
{
    const QString indent = QStringLiteral("  ");
    if (!entry.hasBeside) {
        const int room
            = width - metrics.horizontalAdvance(indent) - metrics.horizontalAdvance(entry.tail);
        return indent + metrics.elidedText(entry.path, Qt::ElideMiddle, room) + entry.tail;
    }
    const QString open = QStringLiteral(" (beside ");
    const QString close = QStringLiteral(")");
    const int room = width - metrics.horizontalAdvance(indent) - metrics.horizontalAdvance(open)
        - metrics.horizontalAdvance(close);
    const QString first = metrics.elidedText(entry.path, Qt::ElideMiddle, room / 2);
    const QString second = metrics.elidedText(
        entry.beside, Qt::ElideMiddle, room - metrics.horizontalAdvance(first));
    return indent + first + open + second + close;
}

Entry plain(const QString &path)
{
    Entry one;
    one.path = path;
    return one;
}

Entry withReason(const QString &path, const QString &why)
{
    Entry one;
    one.path = path;
    one.tail = QStringLiteral(" (") + why + QLatin1Char(')');
    return one;
}

Entry besideReal(const QString &path)
{
    Entry one;
    one.path = path;
    one.beside = setaside::realPathOf(path);
    one.hasBeside = true;
    return one;
}

// The lines of the parts, at most 40 in all with the `already` lines the caller has written. A part
// starts only with room for its heading and one path; the paths no line says are counted by one
// last `and N more`.
QStringList linesOfParts(const QList<Part> &parts, qsizetype already)
{
    const QFontMetrics metrics(QToolTip::font());
    const int width = detailsWidth();
    const auto elide
        = [&](const QString &line) { return metrics.elidedText(line, Qt::ElideMiddle, width); };
    // The lines that fit in `room`; `unnamed` is what no line says.
    const auto build = [&](qsizetype room, qsizetype *unnamed) {
        QStringList lines;
        *unnamed = 0;
        for (const Part &part : parts) {
            const qsizetype left = room - lines.size();
            if (left < 2) { // no room for its heading and one path
                *unnamed += part.entries.size();
                continue;
            }
            lines << elide(part.heading);
            qsizetype named = std::min<qsizetype>(part.entries.size(), kListed);
            // A part over 20 says `and N more` itself, which takes a line of its own.
            const bool says = part.entries.size() > kListed;
            named = std::min<qsizetype>(named, left - 1 - (says ? 1 : 0));
            if (says && named < kListed) // no room for that line: name what fits, say nothing
                named = std::min<qsizetype>(kListed, left - 1);
            for (qsizetype i = 0; i < named; ++i)
                lines << fitEntry(part.entries.at(i), metrics, width);
            if (says && named == kListed && lines.size() < room)
                lines << elide(
                    QStringLiteral("  ") + say("and %1 more").arg(part.entries.size() - kListed));
            else
                *unnamed += part.entries.size() - named;
        }
        return lines;
    };
    qsizetype unnamed = 0;
    const qsizetype cap = detailsLineCap();
    QStringList lines = build(cap - already, &unnamed);
    if (unnamed > 0) {
        lines = build(cap - already - 1, &unnamed);
        lines << elide(say("and %1 more").arg(unnamed));
    }
    return lines;
}

void addPart(QList<Part> *parts, const QString &heading, const QList<Entry> &entries)
{
    if (!entries.isEmpty())
        *parts << Part { heading, entries };
}

QList<Entry> plains(const QStringList &paths)
{
    QList<Entry> out;
    for (const QString &path : paths)
        out << plain(path);
    return out;
}

QList<Entry> besides(const QStringList &paths)
{
    QList<Entry> out;
    for (const QString &path : paths)
        out << besideReal(path);
    return out;
}

QList<Entry> notRemoved(const QList<NotRemovedFile> &first, const QList<NotRemovedFile> &second)
{
    QList<Entry> out;
    for (const NotRemovedFile &file : first)
        out << withReason(file.path, file.why);
    for (const NotRemovedFile &file : second)
        out << withReason(file.path, file.why);
    return out;
}

}

// SH-SCAN-DETAILS: the paths of a scan's report, a part at a time, warnings first, each on its own
// line after two spaces, at most 20 a part and then `  and N more`; a part with none is left out.
// A tooltip cannot scroll (fix-u1): it has at most 40 lines in all, headings included. Once 39
// are written, a last line `and N more` counts every path not named and not counted by a part's
// own `and N more`. Each line is fitted to detailsWidth() (fix-u2c).
QString scanDetails(const ScanReport &report)
{
    QList<Part> parts;
    QList<Entry> notPutBack;
    for (const NotPutBack &file : report.setAsideNotPutBack)
        notPutBack << withReason(file.waiting, file.why);
    addPart(&parts, say("Not put back, set aside by Organise (left where it is):"), notPutBack);
    addPart(&parts, say("Not checked, set aside by Organise (left where it is):"),
        besides(report.setAsideUnchecked));
    addPart(&parts, say("Half-made files not checked (left where they are):"),
        plains(report.leftoversUnchecked));
    addPart(&parts, say("Kept, set aside by Organise (a file has its name):"),
        besides(report.setAsideKept));
    addPart(&parts, say("Put back, set aside by Organise:"), plains(report.setAsidePutBack));
    addPart(&parts, say("Half-made files removed:"), plains(report.leftoversRemoved));
    return linesOfParts(parts, 0).join(QLatin1Char('\n'));
}

// L-OPEN-LEFTOVERS (fix-u2c): the step's whole line first when one ran (one of the 40), then not
// removed, not checked, removed; in each the library's paths before the playlists'.
QString startDetails(const QString &stepNotice, const StartLeftovers &left)
{
    QList<Part> parts;
    addPart(&parts, say("Half-made files not removed (left where they are):"),
        notRemoved(left.notRemovedBesideLibrary, left.notRemovedAmongPlaylists));
    addPart(&parts, say("Half-made files not checked (left where they are):"),
        plains(left.uncheckedBesideLibrary + left.uncheckedAmongPlaylists));
    addPart(&parts, say("Half-made files removed:"),
        plains(left.removedBesideLibrary + left.removedAmongPlaylists));
    QStringList lines;
    if (!stepNotice.isEmpty())
        lines << QFontMetrics(QToolTip::font())
                     .elidedText(stepNotice, Qt::ElideMiddle, detailsWidth());
    lines << linesOfParts(parts, lines.size());
    return lines.join(QLatin1Char('\n'));
}

int detailsLineCapFor(int availableHeight, int lineSpacing)
{
    if (lineSpacing <= 0)
        return kMostLines;
    return std::clamp((availableHeight - kRoomKept) / lineSpacing, kLeastLines, kMostLines);
}

int detailsLineCap()
{
    const QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen)
        return kMostLines;
    return detailsLineCapFor(
        screen->availableGeometry().height(), QFontMetrics(QToolTip::font()).lineSpacing());
}

int detailsWidth()
{
    const QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen)
        return 900;
    return std::min(900, screen->availableGeometry().width() - 100);
}

}
