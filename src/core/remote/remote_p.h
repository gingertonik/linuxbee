#pragma once
#include <QByteArray>
#include <QList>
#include <QNetworkRequest>
#include <QSqlDatabase>
#include <QSqlError>
#include <QString>
#include <QUrl>
#include <QVariant>

#include <optional>
#include <utility>

// What the Sync (remote.cpp) and the Check (servers.cpp) share, so that RM-AUTH, RM-ONLY, RM-HTTP
// and the request's bounds are written once.
namespace linuxbee::remote {
class Catalogue;
}

namespace linuxbee::remote::detail {

// RM-HELD: the words for a catalogue that was lost: damagedWords for one that is damaged, else
// lostWords. Defined in remote.cpp.
QString lossWords(const Catalogue &catalogue);

// RM-HTTP: the address is an http or https one, and plain http is allowed to it. Empty when so.
QString httpProblem(const QUrl &address);

// RM-ONLY, then RM-HTTP: whether the address may be reached at all. Empty when it may.
QString addressProblem(const QUrl &address);

// RM-AUTH: the address of an endpoint, with no query at all.
QUrl requestUrl(const QUrl &address, const QString &endpoint);

// RM-AUTH: the form body of a request, holding the API key and none of u, p, t, s.
QByteArray formBody(const QString &apiKey, const QList<std::pair<QString, QString>> &params);

// RM-AUTH, RM-TIMEOUT: a request for an endpoint, as a form POST, with the user agent, the bound on
// silence and no redirect followed.
QNetworkRequest buildRequest(const QUrl &address, const QString &endpoint, int timeoutMs);

// RM-RATE: put every change still waiting in the queue of this remote.db (kept rows aside) over
// what its catalogue says, in order. For the sync's store, inside its transaction. A file with no
// queue, or with one that holds no changes yet, is left as it is. False when the file refused.
// Defined in plays.cpp.
// `met`: the database's own error, where one statement gave it (RM-HELD).
bool reapplyWaitingChanges(const QSqlDatabase &db, QString *error, QSqlError *met);

// What a kept song can be matched again by (RM-PLAYS, RM-MBID), as its catalogue row had it.
struct SongKeys {
    QVariant albumId, album, albumArtist, disc, track, title, mbid;
};

// RM-PLAYS, a vanished id: the one song of this catalogue the keys name. False when the id is still
// there, when nothing fits, or when more than one does; nothing when a look failed, which is no
// news (RM-LOOK). Defined in plays.cpp.
std::optional<bool> findAgain(
    const QSqlDatabase &db, const QString &songId, const SongKeys &keys, QString *found);

// Scheme, host, port and path, a trailing "/" aside: what makes two addresses one server
// (carrying). Defined in plays.cpp.
QString serverAddressKey(const QUrl &address);

}
