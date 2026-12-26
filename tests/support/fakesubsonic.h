// LOCKED TEST SUPPORT (design-14 §7): a fake OpenSubsonic server, in the test's own process, on
// 127.0.0.1 and a port the system picks. Written by the planner, not the builder; never edited by the
// builder. Header-only: a test includes it as "support/fakesubsonic.h".
//
// It answers the endpoints linuxBee uses (ping, search3, getAlbumList2, getPlaylists, getPlaylist,
// getScanStatus) from the catalogue the test gives it, as Navidrome 0.65 does in JSON, by GET or by POST
// with a form body (the formPost extension), checks the API key the way Navidrome does (error 44 for a
// wrong key, 43 for a key sent with other credentials), records every request, and makes faults on
// demand. It never reaches anything else.
// Round 2 (N-1 round 2, after the review of N-1): POST bodies; the request line's own query kept apart;
// scan status with a last-scan time; and faults: a hook after each song page, a server that ignores the
// offset, an answer dripped a byte at a time, an answer padded past a size, an answer cut short, a
// redirect. Requests that are not to /rest/ (a stray connection from another program) are kept
// apart in `strays`.
#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <functional>
#include <memory>

namespace linuxbee::test {

class FakeSubsonic {
public:
    struct Song {
        QString id, title, artist, album, albumId, albumArtist, genre, suffix = QStringLiteral("flac");
        int track = 0, disc = 0, year = 0, duration = 0, bitRate = 0, samplingRate = 44100, channelCount = 2;
        qint64 size = 0;
        int userRating = 0; // 0: none
        bool starred = false;
        int playCount = 0;
        QByteArray audio; // (N-5a) what `stream` sends for this song
        QString mbid; // (N-9a) the recording's MusicBrainz id
    };
    struct Album {
        QString id, name, artist;
        int year = 0, songCount = 0;
    };
    struct Playlist {
        QString id, name, owner = QStringLiteral("linuxbee-test"), changed = QStringLiteral("2026-12-09T03:00:00Z");
        bool readonly = false;
        QStringList songIds; // in order; an id may be there twice
        // (N-8a round 2) ids of songIds whose files are missing just now: getPlaylist leaves them out
        // (persistence/playlist_repository.go:160-161), getPlaylists' songCount counts them (:329-351)
        // (LISTS-COUNT) Each list answer, read once more in v0.65.0. All three are built by server/subsonic/playlists.go:142-163
        // from the playlist's row: id, name, songCount, duration, created, changed (updated_at), comment, owner, public,
        // coverArt; readonly by :165-184 (a smart list, another user's, or one synced from a file). They differ in songCount:
        //   getPlaylists    :19-31, GetAll: the row's song_count, set at each write (refreshCounters, playlist_repository.go:329-361)
        //                   over every song of the list, its file missing or not.
        //   getPlaylist     :43-60, GetWithTracks: SetTracks sets it to the number of songs SHOWN (playlist_repository.go:160-167,
        //                   model/playlist.go:72-85). So it never says that songs are hidden.
        //   createPlaylist  :62-80: its answer is getPlaylist's.
        // songCount has no omitempty (responses/responses.go:310): it is always told; `entry` has (:336). `changed` is one
        // column in all three: two answers with the same one are of the same state of the list (but for what moves none).
        // More than 50,000 songs in one request: error 0 (:135-140, conf/configuration.go:1144). Not in the fake.
        QStringList hidden = {}; // a default, so that a list of values may leave it out
    };
    struct Request {
        QString endpoint; // "search3", without "/rest/" or ".view"
        QUrlQuery query; // every parameter: the request line's and a POST form body's
        QUrlQuery urlQuery; // the request line's own query only
        QByteArray method; // "GET" or "POST"
        QByteArray userAgent;
        QByteArray range; // (N-5a) the request's Range header, as sent; empty when none
    };

    QList<Song> songs;
    QList<Album> albums;
    QList<Playlist> playlists;
    QString key = QStringLiteral("nds_FakeKeyForTests0000000"); // the one API key it accepts
    int authError = 0; // when not 0, every call but getOpenSubsonicExtensions answers this error code
    int cutSearchPage = -1; // the search3 page (0-based, by songOffset / songCount) answered by a cut
    int delayMs = 0; // every answer waits this long
    // getScanStatus: whether a scan runs, and when the last one ended.
    bool scanning = false;
    QString lastScan = QStringLiteral("2026-12-09T02:00:00Z");
    // Faults.
    std::function<void(int page)> afterSearchPage; // called once a song page has been answered
    // (round 3) Called with the endpoint and the whole body of every ok answer before it is sent: a
    // test may change it to any shape. The endpoint being answered is in `answering`.
    std::function<void(const QString &endpoint, QJsonObject *body)> reshape;
    QString answering;
    bool ignoreOffset = false; // every search3 and getAlbumList2 answers its first page
    int dripMs = 0; // when not 0, an answer's body is sent one byte every this many ms
    qint64 padBytes = 0; // spaces after the JSON (still valid JSON), this many
    bool truncateBody = false; // the answer says it is longer than it is, and the connection ends
    bool redirect = false; // every request is answered 302, to another path on this server
    int httpStatus = 0; // (N-2 round 2) when not 0, every /rest/ request is answered with this HTTP
                        // status and an empty body: an answer that is not Subsonic's
    bool searchAnswerWithoutResult = false; // an ok answer to search3 with no searchResult3 in it
    QList<Request> requests; // the client's calls: every request to /rest/
    // (N-5a) `stream`'s faults. The first stream answer that passes `cutAtPercent` per cent of the song
    // stops there (the connection ends before its Content-Length), and for `refuseForMs` after it, every
    // stream request is closed with no answer. `streamDelayMs`: each stream answer waits this long first.
    int cutAtPercent = -1;
    int refuseForMs = 0;
    int streamDelayMs = 0;
    // (N-9b1 round 2) for one stream request: 0 the song; 1 its head, then a byte every 100 ms; 2 no Content-Length, and
    // the last byte missing; 3 its first half, and the connection ends;
    // 4 the song, 10,000 bytes every 100 ms; -100 or less a plain HTTP answer of that status.
    std::function<int(const Request &)> streamAs;
    // (N-9b1 round 3) paths ("/n2") this server is reached under too, as behind a proxy: addresses of their own.
    QStringList prefixes;
    // (N-6) `scrobble` is answered ok, for any id, as Navidrome does. The first `silentSubmissions` scrobbles with
    // submission=true are read (and recorded) and then closed with no answer: a send whose fate is unknown.
    int silentSubmissions = 0;
    bool mbidAsNumber = false; // (N-9a) every song's musicBrainzId is sent as a number
    // (N-8a round 2) The write endpoints answer as Navidrome v0.65.0's source does (tag b2debbb); the lines are named
    // at each. And faults:
    bool nd = true; // createPlaylist as Navidrome 0.65 does (core/playlists/playlists.go Create)
    std::function<int(const Request &)> pre; // before an answer: 0 go on, >0 that error, -1 close with no answer,
                                            // -100 or less: a plain HTTP answer of that status (a proxy's)
    std::function<int(const Request &)> post; // after a change was made: 0 answer, -1 close, -2 truncated JSON, -3 empty ok, -4 answer very late,
                                             // (N-8a round 3) -100 or less: a plain HTTP answer of that status
    std::function<void()> listed; // (N8A-LOCKS) getPlaylists has been answered
    std::function<void(const QString &)> checked; // getPlaylist has been answered for this id
    int madeNew = 0; // lists made by createPlaylist without playlistId
    QByteArray rawBodies; // every form body
    QList<QByteArray> heads; // every request's head
    int listChanges = 0; // (N-8a) how many lists createPlaylist or deletePlaylist changed; each moves `changed`
    // (N-8a) a list changed by someone else: its songs and a new `changed`
    void changeListElsewhere(const QString &id, const QStringList &songIds)
    {
        for (Playlist &p : playlists)
            if (p.id == id) {
                p.songIds = songIds;
                p.changed = QStringLiteral("2026-12-21T09:%1:00Z").arg(++listChanges, 2, 10, QLatin1Char('0'));
            }
    }
    // (N-5a) the bytes the stream answers still open have not yet handed to the system: a client that
    // reads no more holds the server back only if the relay between them stops reading too.
    qint64 streamUnsent() const
    {
        qint64 n = 0;
        for (const QPointer<QTcpSocket> &s : m_streams)
            if (s)
                n += s->bytesToWrite();
        return n;
    }
    // Anything else that reached the port (another program's stray connection to a port it once
    // used, seen 1 in 200 runs on a busy machine): answered 404, kept apart, never counted above.
    QList<QByteArray> strays;

    FakeSubsonic()
        : m_server(std::make_unique<QTcpServer>())
    {
        QObject::connect(m_server.get(), &QTcpServer::newConnection, m_server.get(), [this] {
            while (QTcpSocket *socket = m_server->nextPendingConnection())
                serve(socket);
        });
    }

    bool listen() { return m_server->listen(QHostAddress::LocalHost, 0); }
    QUrl url() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server->serverPort())); }

    // The requests to one endpoint, in order.
    QList<Request> requestsTo(const QString &endpoint) const
    {
        QList<Request> out;
        for (const Request &r : requests)
            if (r.endpoint == endpoint)
                out.append(r);
        return out;
    }

    // `count` songs over `count / perAlbum` albums, with ids s0..s(n-1) and a0..
    void fill(int count, int perAlbum = 10)
    {
        songs.clear();
        albums.clear();
        for (int i = 0; i < count; ++i) {
            Song s;
            s.id = QStringLiteral("s%1").arg(i);
            s.title = QStringLiteral("Song %1").arg(i);
            s.artist = QStringLiteral("Artist %1").arg(i / perAlbum % 7);
            s.albumId = QStringLiteral("a%1").arg(i / perAlbum);
            s.album = QStringLiteral("Album %1").arg(i / perAlbum);
            s.albumArtist = s.artist;
            s.track = i % perAlbum + 1;
            s.disc = 1;
            s.year = 2000 + i / perAlbum % 20;
            s.duration = 180 + i % 60;
            s.bitRate = 900;
            s.size = 20000000 + i;
            songs.append(s);
            if (i % perAlbum == 0) {
                Album a;
                a.id = s.albumId;
                a.name = s.album;
                a.artist = s.albumArtist;
                a.year = s.year;
                albums.append(a);
            }
            ++albums.last().songCount;
        }
    }

private:
    std::unique_ptr<QTcpServer> m_server;
    bool m_cutDone = false; // N-5a: the one cut was made
    QList<QPointer<QTcpSocket>> m_streams; // N-5a: the stream answers' sockets
    QElapsedTimer m_refusing; // N-5a: running from the cut while refusals last

    // N-5a: a song's bytes, from `Range: bytes=A-` or `bytes=A-B`, as Navidrome's `format=raw` stream.
    void stream(QTcpSocket *socket, const Request &r)
    {
        if (m_refusing.isValid() && m_refusing.elapsed() < refuseForMs) {
            socket->abort();
            return;
        }
        const QString id = r.query.queryItemValue(QStringLiteral("id"), QUrl::FullyDecoded); // (N-9b1) any id
        const auto song = std::find_if(songs.cbegin(), songs.cend(), [&id](const Song &s) { return s.id == id; });
        if (song == songs.cend())
            return error(socket, 70);
        const QByteArray &all = song->audio;
        const qint64 size = all.size();
        qint64 from = 0, to = size - 1;
        bool partial = false;
        if (r.range.startsWith("bytes=")) {
            const QList<QByteArray> ends = r.range.mid(6).split('-');
            from = ends.value(0).toLongLong();
            if (!ends.value(1).isEmpty())
                to = std::min(to, ends.value(1).toLongLong());
            partial = true;
        }
        if (from >= size || from > to) {
            socket->write("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */" + QByteArray::number(size)
                + "\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
            socket->disconnectFromHost();
            return;
        }
        QByteArray head = partial ? QByteArray("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes ")
                + QByteArray::number(from) + '-' + QByteArray::number(to) + '/' + QByteArray::number(size) + "\r\n"
                                  : QByteArray("HTTP/1.1 200 OK\r\n");
        head += "Content-Type: audio/" + song->suffix.toLatin1() + "\r\nAccept-Ranges: bytes\r\nConnection: close\r\n";
        head += "Content-Length: " + QByteArray::number(to - from + 1) + "\r\n\r\n";
        QByteArray body = all.mid(from, to - from + 1);
        const qint64 cutAt = cutAtPercent >= 0 ? size * cutAtPercent / 100 : -1;
        const bool cut = cutAt >= 0 && !m_cutDone && cutAt > from && cutAt <= to;
        if (cut) {
            body.truncate(cutAt - from);
            m_cutDone = true;
        }
        QPointer<QTcpSocket> guard(socket);
        m_streams.append(guard);
        const int as = streamAs ? streamAs(r) : 0;
        if (as <= -100)
            return page(socket, -as);
        if (as == 1 || as == 4) {
            const qsizetype piece = as == 1 ? 1 : 10000;
            socket->write(head);
            auto *drip = new QTimer(socket);
            auto at = std::make_shared<qsizetype>(0);
            QObject::connect(drip, &QTimer::timeout, socket, [socket, body, at, piece] {
                socket->write(body.mid(*at, piece));
                *at += piece;
                if (*at >= body.size())
                    socket->disconnectFromHost();
            });
            drip->start(100);
            return;
        }
        if (as == 2) {
            head.replace("Content-Length: " + QByteArray::number(to - from + 1) + "\r\n", "");
            body.chop(1);
        } else if (as == 3) {
            body.truncate(body.size() / 2);
        }
        QTimer::singleShot(streamDelayMs, socket, [this, guard, head, body, cut] {
            if (!guard)
                return;
            guard->write(head + body);
            if (cut)
                m_refusing.start();
            guard->disconnectFromHost();
        });
    }

    void serve(QTcpSocket *socket)
    {
        auto buffer = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
            *buffer += socket->readAll();
            const qsizetype end = buffer->indexOf("\r\n\r\n");
            if (end < 0)
                return;
            heads.append(buffer->left(end));
            const QList<QByteArray> lines = buffer->left(end).split('\n');
            qint64 length = 0;
            for (const QByteArray &line : lines)
                if (line.toLower().startsWith("content-length:"))
                    length = line.mid(15).trimmed().toLongLong();
            if (buffer->size() < end + 4 + length)
                return; // the body is not all here yet
            const QByteArray body = buffer->mid(end + 4, length);
            rawBodies += body + '\n';
            buffer->clear();
            const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
            Request r;
            r.method = first.value(0);
            const QUrl target(QString::fromLatin1(first.value(1)));
            QString path = target.path();
            for (const QString &prefix : std::as_const(prefixes))
                if (path.startsWith(prefix + QLatin1String("/rest/")))
                    path.remove(0, prefix.size());
            if (!path.startsWith(QLatin1String("/rest/"))) {
                strays.append(lines.value(0).trimmed());
                socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
                socket->disconnectFromHost();
                return;
            }
            path.remove(QStringLiteral("/rest/"));
            path.remove(QStringLiteral(".view"));
            r.endpoint = path;
            r.urlQuery = QUrlQuery(target);
            r.query = r.urlQuery;
            const QUrlQuery form(QString::fromUtf8(body).replace(QLatin1Char('+'), QLatin1Char(' ')));
            for (const auto &item : form.queryItems(QUrl::FullyDecoded))
                r.query.addQueryItem(item.first, // (N-9b1) decoded once: a `%` in a value stays one
                    QString(item.second).replace(QLatin1Char('%'), QStringLiteral("%25")));
            for (const QByteArray &line : lines) {
                if (line.toLower().startsWith("user-agent:"))
                    r.userAgent = line.mid(11).trimmed();
                if (line.toLower().startsWith("range:"))
                    r.range = line.mid(6).trimmed();
            }
            requests.append(r);
            QPointer<QTcpSocket> guard(socket);
            QTimer::singleShot(delayMs, socket, [this, guard, r] {
                if (guard)
                    answer(guard, r);
            });
        });
    }

    QJsonObject songJson(const Song &s) const
    {
        QJsonObject o { { QStringLiteral("id"), s.id }, { QStringLiteral("title"), s.title },
            { QStringLiteral("artist"), s.artist }, { QStringLiteral("album"), s.album },
            { QStringLiteral("albumId"), s.albumId }, { QStringLiteral("displayAlbumArtist"), s.albumArtist },
            { QStringLiteral("track"), s.track }, { QStringLiteral("discNumber"), s.disc },
            { QStringLiteral("year"), s.year }, { QStringLiteral("duration"), s.duration },
            { QStringLiteral("bitRate"), s.bitRate }, { QStringLiteral("samplingRate"), s.samplingRate },
            { QStringLiteral("channelCount"), s.channelCount }, { QStringLiteral("suffix"), s.suffix },
            { QStringLiteral("size"), double(s.size) }, { QStringLiteral("playCount"), s.playCount },
            { QStringLiteral("isDir"), false }, { QStringLiteral("type"), QStringLiteral("music") } };
        o.insert(QStringLiteral("musicBrainzId"), mbidAsNumber ? QJsonValue(5) : QJsonValue(s.mbid)); // (N-9a)
        if (!s.genre.isEmpty())
            o.insert(QStringLiteral("genre"), s.genre);
        if (s.userRating > 0)
            o.insert(QStringLiteral("userRating"), s.userRating);
        if (s.starred)
            o.insert(QStringLiteral("starred"), QStringLiteral("2026-12-01T10:00:00Z"));
        return o;
    }

    void send(QTcpSocket *socket, const QByteArray &head, const QByteArray &body)
    {
        if (truncateBody) {
            socket->write(head + "Content-Length: " + QByteArray::number(body.size() + 100) + "\r\n\r\n" + body);
            socket->disconnectFromHost();
            return;
        }
        socket->write(head + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n");
        if (dripMs <= 0) {
            socket->write(body);
            socket->disconnectFromHost();
            return;
        }
        // One byte at a time: each byte keeps a stall timer alive, but the answer never ends in time.
        auto at = std::make_shared<qsizetype>(0);
        auto timer = new QTimer(socket);
        QPointer<QTcpSocket> guard(socket);
        QObject::connect(timer, &QTimer::timeout, socket, [guard, timer, body, at] {
            if (!guard)
                return;
            if (*at >= body.size()) {
                timer->stop();
                guard->disconnectFromHost();
                return;
            }
            guard->write(body.mid((*at)++, 1));
        });
        timer->start(dripMs);
    }

    void reply(QTcpSocket *socket, const QJsonObject &payload, bool ok = true)
    {
        QJsonObject body { { QStringLiteral("status"), ok ? QStringLiteral("ok") : QStringLiteral("failed") },
            { QStringLiteral("version"), QStringLiteral("1.16.1") }, { QStringLiteral("type"), QStringLiteral("navidrome") },
            { QStringLiteral("serverVersion"), QStringLiteral("0.65.0 (fake)") }, { QStringLiteral("openSubsonic"), true } };
        for (auto it = payload.begin(); it != payload.end(); ++it)
            body.insert(it.key(), it.value());
        if (ok && reshape)
            reshape(answering, &body);
        QByteArray json = QJsonDocument(QJsonObject { { QStringLiteral("subsonic-response"), body } })
                              .toJson(QJsonDocument::Compact);
        if (padBytes > 0)
            json.append(QByteArray(padBytes, ' '));
        send(socket, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n", json);
    }

    void error(QTcpSocket *socket, int code)
    {
        reply(socket,
            { { QStringLiteral("error"),
                QJsonObject { { QStringLiteral("code"), code }, { QStringLiteral("message"), QStringLiteral("fake error") } } } },
            false);
    }

    void page(QTcpSocket *socket, int status) // not Navidrome's own: a proxy's, or a broken server's
    {
        const QByteArray text("<html>not Navidrome</html>");
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " Fake\r\nContent-Type: text/html\r\nConnection: close\r\n"
                                                                 "Content-Length: "
            + QByteArray::number(text.size()) + "\r\n\r\n" + text);
        socket->disconnectFromHost();
    }

    // The songs getPlaylist shows of a list, in order: those the server holds, but the hidden ones.
    QJsonArray shownOf(const Playlist &p) const
    {
        QJsonArray entries;
        for (const QString &songId : p.songIds)
            for (const Song &s : songs)
                if (s.id == songId && !p.hidden.contains(songId)) {
                    entries.append(songJson(s));
                    break;
                }
        return entries;
    }

    void answer(QTcpSocket *socket, const Request &r)
    {
        answering = r.endpoint;
        const QUrlQuery &q = r.query;
        if (httpStatus) {
            socket->write("HTTP/1.1 " + QByteArray::number(httpStatus)
                + " Fake\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
            socket->disconnectFromHost();
            return;
        }
        if (redirect) {
            socket->write("HTTP/1.1 302 Found\r\nLocation: " + url().toString().toUtf8()
                + "/rest/elsewhere\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
            socket->disconnectFromHost();
            return;
        }
        if (r.endpoint != QLatin1String("getOpenSubsonicExtensions")) {
            if (q.hasQueryItem(QStringLiteral("apiKey"))
                && (q.hasQueryItem(QStringLiteral("u")) || q.hasQueryItem(QStringLiteral("p"))
                    || q.hasQueryItem(QStringLiteral("t")) || q.hasQueryItem(QStringLiteral("s"))))
                return error(socket, 43);
            if (authError)
                return error(socket, authError);
            if (q.queryItemValue(QStringLiteral("apiKey")) != key)
                return error(socket, 44);
        }
        if (pre) {
            const int what = pre(r);
            if (what > 0)
                return error(socket, what == 9999 ? 0 : what);
            if (what <= -100)
                return page(socket, -what);
            if (what < 0) {
                socket->abort();
                return;
            }
        }
        if (r.endpoint == QLatin1String("stream"))
            return stream(socket, r);
        if (r.endpoint == QLatin1String("updatePlaylist")) { // server/subsonic/playlists.go UpdatePlaylist: the
            // name when given, songIndexToRemove, songIdToAdd; an ok answer with no list in it
            for (Playlist &p : playlists) {
                if (p.id != q.queryItemValue(QStringLiteral("playlistId")))
                    continue;
                if (p.readonly)
                    return error(socket, 50);
                QList<int> out;
                for (const QString &at : q.allQueryItemValues(QStringLiteral("songIndexToRemove")))
                    out.append(at.toInt());
                // (N-8a round 3) the indexes count the songs shown, not the hidden ones (core/playlists/playlists.go:214-225)
                QList<int> shown;
                for (int at = 0; at < p.songIds.size(); ++at)
                    if (!p.hidden.contains(p.songIds.at(at)))
                        shown.append(at);
                std::sort(out.begin(), out.end(), std::greater<int>());
                for (int at : out)
                    if (at >= 0 && at < shown.size())
                        p.songIds.removeAt(shown.at(at));
                p.songIds.append(q.allQueryItemValues(QStringLiteral("songIdToAdd")));
                if (q.hasQueryItem(QStringLiteral("name")))
                    p.name = q.queryItemValue(QStringLiteral("name"));
                p.changed = QStringLiteral("2026-12-21T07:%1:00Z").arg(++listChanges, 2, 10, QLatin1Char('0'));
                const int what = post ? post(r) : 0;
                if (what <= -100)
                    return page(socket, -what);
                if (what == -1) {
                    socket->abort();
                    return;
                }
                return reply(socket, {});
            }
            return error(socket, 70);
        }
        if (r.endpoint == QLatin1String("ping"))
            return reply(socket, {});
        if (r.endpoint == QLatin1String("createPlaylist")) { // (N-8a) with playlistId: the whole list replaced
            const QString id = q.queryItemValue(QStringLiteral("playlistId"));
            const QStringList songsGiven = q.allQueryItemValues(QStringLiteral("songId"));
            Playlist *p = nullptr;
            if (id.isEmpty() && q.queryItemValue(QStringLiteral("name")).isEmpty())
                return error(socket, 0); // server/subsonic/playlists.go CreatePlaylist: "required parameter name is missing"
            if (id.isEmpty()) {
                Playlist made;
                made.id = QStringLiteral("pl-new%1").arg(playlists.size());
                playlists.append(made);
                ++madeNew;
                p = &playlists.last();
            } else {
                for (Playlist &each : playlists)
                    if (each.id == id)
                        p = &each;
                if (!p)
                    return error(socket, 70);
                if (p->readonly)
                    return error(socket, 50);
            }
            if (q.hasQueryItem(QStringLiteral("name")) && (!nd || id.isEmpty())) // playlists.go:155-170: name read for a new list only
                p->name = q.queryItemValue(QStringLiteral("name"));
            if (!nd) {
                p->songIds = songsGiven;
            } else if (!songsGiven.isEmpty()) { // playlist_repository.go:135-138: no tracks given, none changed
                p->songIds.clear();
                // the whole list is replaced (:271-306), what was hidden with it; a song given whose file is missing
                // is taken (keepAccessible asks for no file), and stays hidden
                p->hidden.removeIf([&songsGiven](const QString &each) { return !songsGiven.contains(each); });
                for (const QString &given : songsGiven) // :310-326 keepAccessible: an unknown id is dropped
                    for (const Song &each : songs)
                        if (each.id == given) {
                            p->songIds.append(given);
                            break;
                        }
            }
            p->changed = QStringLiteral("2026-12-21T08:%1:00Z").arg(++listChanges, 2, 10, QLatin1Char('0'));
            if (post) {
                const int what = post(r);
                if (what == -1) {
                    socket->abort();
                    return;
                }
                if (what == -2) {
                    const QByteArray half("{\"subsonic-response\":{\"status\":\"ok\",\"playlist\":{\"id\":");
                    return send(socket, "HTTP/1.1 200 OK\r\nConnection: close\r\n", half);
                }
                if (what == -3)
                    return reply(socket, {});
                if (what == -4)
                    return; // never answered
                if (what <= -100)
                    return page(socket, -what);
            }
            // (N-8a round 3) the answer is getPlaylist's (server/subsonic/playlists.go:79): the songs shown, and their count
            const QJsonArray entries = shownOf(*p);
            QJsonObject o { { QStringLiteral("id"), p->id }, { QStringLiteral("name"), p->name },
                { QStringLiteral("owner"), p->owner }, { QStringLiteral("songCount"), int(entries.size()) },
                { QStringLiteral("changed"), p->changed }, { QStringLiteral("readonly"), p->readonly } };
            if (!entries.isEmpty())
                o.insert(QStringLiteral("entry"), entries);
            return reply(socket, { { QStringLiteral("playlist"), o } });
        }
        if (r.endpoint == QLatin1String("deletePlaylist")) { // (N-8a)
            const QString id = q.queryItemValue(QStringLiteral("id"));
            for (qsizetype i = 0; i < playlists.size(); ++i) {
                if (playlists.at(i).id != id)
                    continue;
                if (playlists.at(i).readonly)
                    return error(socket, 50);
                playlists.removeAt(i);
                ++listChanges;
                const int what = post ? post(r) : 0;
                if (what <= -100)
                    return page(socket, -what);
                if (what == -1) {
                    socket->abort();
                    return;
                }
                return reply(socket, {});
            }
            return error(socket, 70);
        }
        if (r.endpoint == QLatin1String("setRating") || r.endpoint == QLatin1String("star")
            || r.endpoint == QLatin1String("unstar")) { // (N-7a) kept, so a later sync sees it
            // server/subsonic/media_annotation.go: setRating of an id it does not hold is error 70 (:54-57, api.go:306);
            // star and unstar skip one and answer ok (:131-138)
            if (r.endpoint == QLatin1String("setRating")
                && std::none_of(songs.cbegin(), songs.cend(),
                    [&q](const Song &song) { return song.id == q.queryItemValue(QStringLiteral("id")); }))
                return error(socket, 70);
            const QString id = q.queryItemValue(QStringLiteral("id"));
            for (Song &song : songs) {
                if (song.id != id)
                    continue;
                if (r.endpoint == QLatin1String("setRating"))
                    song.userRating = q.queryItemValue(QStringLiteral("rating")).toInt();
                else
                    song.starred = r.endpoint == QLatin1String("star");
            }
            return reply(socket, {});
        }
        // (BUSY-LOOK round 2) server/subsonic/browsing.go:245-263: the song, or error 70 for an id it does not hold
        if (r.endpoint == QLatin1String("getSong")) {
            for (const Song &song : std::as_const(songs))
                if (song.id == q.queryItemValue(QStringLiteral("id")))
                    return reply(socket, { { QStringLiteral("song"), songJson(song) } });
            return error(socket, 70);
        }
        // server/subsonic/media_annotation.go:173-203: ok whatever becomes of it, an id it does not hold too
        // (core/scrobbler/play_tracker.go:487-490: it is logged there, and dropped)
        if (r.endpoint == QLatin1String("scrobble")) { // (N-6)
            if (q.queryItemValue(QStringLiteral("submission")) != QLatin1String("false") && silentSubmissions > 0) {
                --silentSubmissions;
                socket->abort();
                return;
            }
            return reply(socket, {});
        }
        if (r.endpoint == QLatin1String("getScanStatus"))
            return reply(socket,
                { { QStringLiteral("scanStatus"),
                    QJsonObject { { QStringLiteral("scanning"), scanning }, { QStringLiteral("count"), int(songs.size()) },
                        { QStringLiteral("lastScan"), lastScan } } } });
        if (r.endpoint == QLatin1String("search3")) {
            const int count = q.queryItemValue(QStringLiteral("songCount")).toInt();
            const int offset = ignoreOffset ? 0 : q.queryItemValue(QStringLiteral("songOffset")).toInt();
            if (count > 0 && cutSearchPage >= 0 && offset / count == cutSearchPage) {
                socket->abort(); // the connection is cut: no answer at all
                return;
            }
            if (searchAnswerWithoutResult)
                return reply(socket, {});
            QJsonArray list;
            for (int i = offset; i < std::min<int>(offset + count, int(songs.size())); ++i)
                list.append(songJson(songs.at(i)));
            QJsonObject result;
            if (!list.isEmpty())
                result.insert(QStringLiteral("song"), list);
            reply(socket, { { QStringLiteral("searchResult3"), result } });
            if (afterSearchPage && count > 0)
                afterSearchPage(offset / count);
            return;
        }
        if (r.endpoint == QLatin1String("getAlbumList2")) {
            const int size = q.queryItemValue(QStringLiteral("size")).toInt();
            const int offset = ignoreOffset ? 0 : q.queryItemValue(QStringLiteral("offset")).toInt();
            QJsonArray list;
            for (int i = offset; i < std::min<int>(offset + size, int(albums.size())); ++i) {
                const Album &a = albums.at(i);
                list.append(QJsonObject { { QStringLiteral("id"), a.id }, { QStringLiteral("name"), a.name },
                    { QStringLiteral("artist"), a.artist }, { QStringLiteral("year"), a.year },
                    { QStringLiteral("songCount"), a.songCount } });
            }
            QJsonObject result;
            if (!list.isEmpty())
                result.insert(QStringLiteral("album"), list);
            return reply(socket, { { QStringLiteral("albumList2"), result } });
        }
        if (r.endpoint == QLatin1String("getPlaylists")) {
            QJsonArray list;
            for (const Playlist &p : playlists)
                list.append(QJsonObject { { QStringLiteral("id"), p.id }, { QStringLiteral("name"), p.name },
                    { QStringLiteral("owner"), p.owner }, { QStringLiteral("songCount"), int(p.songIds.size()) },
                    { QStringLiteral("changed"), p.changed }, { QStringLiteral("readonly"), p.readonly } });
            QJsonObject result;
            if (!list.isEmpty())
                result.insert(QStringLiteral("playlist"), list);
            reply(socket, { { QStringLiteral("playlists"), result } });
            if (listed)
                listed(); // a list may change here: before getPlaylist is asked
            return;
        }
        if (r.endpoint == QLatin1String("getPlaylist")) {
            const QString id = q.queryItemValue(QStringLiteral("id"));
            for (const Playlist &p : playlists) {
                if (p.id != id)
                    continue;
                const QJsonArray entries = shownOf(p);
                QJsonObject o { { QStringLiteral("id"), p.id }, { QStringLiteral("name"), p.name },
                    { QStringLiteral("owner"), p.owner }, { QStringLiteral("songCount"), int(entries.size()) },
                    { QStringLiteral("changed"), p.changed }, { QStringLiteral("readonly"), p.readonly } };
                if (!entries.isEmpty())
                    o.insert(QStringLiteral("entry"), entries);
                reply(socket, { { QStringLiteral("playlist"), o } });
                if (checked)
                    checked(id); // the list may change here: between the check and the write
                return;
            }
            return error(socket, 70);
        }
        socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        socket->disconnectFromHost();
    }
};

}
