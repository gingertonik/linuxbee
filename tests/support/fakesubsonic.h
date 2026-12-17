// LOCKED TEST SUPPORT (design-14 §7): a fake OpenSubsonic server, in the test's own process, on
// 127.0.0.1 and a port the system picks. Written by the planner, not the builder; never edited by the
// builder. Header-only, so that the tests' CMake glob needs no change: a test includes it as
// "../support/fakesubsonic.h".
//
// It answers the endpoints linuxBee uses (ping, search3, getAlbumList2, getPlaylists, getPlaylist,
// getScanStatus) from the catalogue the test gives it, as Navidrome 0.65 does in JSON, checks the API
// key the way Navidrome does (error 44 for a wrong key, 43 for a key sent with other credentials),
// records every request, and makes faults on demand. It never reaches anything else.
#pragma once

#include <QByteArray>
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
    };
    struct Album {
        QString id, name, artist;
        int year = 0, songCount = 0;
    };
    struct Playlist {
        QString id, name, owner = QStringLiteral("linuxbee-test"), changed = QStringLiteral("2026-12-09T03:00:00Z");
        bool readonly = false;
        QStringList songIds; // in order; an id may be there twice
    };
    struct Request {
        QString endpoint; // "search3", without "/rest/" or ".view"
        QUrlQuery query;
        QByteArray userAgent;
    };

    QList<Song> songs;
    QList<Album> albums;
    QList<Playlist> playlists;
    QString key = QStringLiteral("nds_FakeKeyForTests0000000"); // the one API key it accepts
    int authError = 0; // when not 0, every call but getOpenSubsonicExtensions answers this error code
    int cutSearchPage = -1; // the search3 page (0-based, by songOffset / songCount) answered by a cut
    int delayMs = 0; // every answer waits this long
    QList<Request> requests;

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

    void serve(QTcpSocket *socket)
    {
        auto buffer = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
            *buffer += socket->readAll();
            const qsizetype end = buffer->indexOf("\r\n\r\n");
            if (end < 0)
                return;
            const QList<QByteArray> lines = buffer->left(end).split('\n');
            buffer->clear();
            const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
            Request r;
            const QUrl target(QString::fromLatin1(first.value(1)));
            QString path = target.path();
            path.remove(QStringLiteral("/rest/"));
            path.remove(QStringLiteral(".view"));
            r.endpoint = path;
            r.query = QUrlQuery(target);
            for (const QByteArray &line : lines)
                if (line.toLower().startsWith("user-agent:"))
                    r.userAgent = line.mid(11).trimmed();
            requests.append(r);
            QPointer<QTcpSocket> guard(socket);
            QTimer::singleShot(delayMs, socket, [this, guard, r] {
                if (guard)
                    answer(guard, r);
            });
        });
    }

    static QJsonObject songJson(const Song &s)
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
        if (!s.genre.isEmpty())
            o.insert(QStringLiteral("genre"), s.genre);
        if (s.userRating > 0)
            o.insert(QStringLiteral("userRating"), s.userRating);
        if (s.starred)
            o.insert(QStringLiteral("starred"), QStringLiteral("2026-12-01T10:00:00Z"));
        return o;
    }

    void reply(QTcpSocket *socket, const QJsonObject &payload, bool ok = true)
    {
        QJsonObject body { { QStringLiteral("status"), ok ? QStringLiteral("ok") : QStringLiteral("failed") },
            { QStringLiteral("version"), QStringLiteral("1.16.1") }, { QStringLiteral("type"), QStringLiteral("navidrome") },
            { QStringLiteral("serverVersion"), QStringLiteral("0.65.0 (fake)") }, { QStringLiteral("openSubsonic"), true } };
        for (auto it = payload.begin(); it != payload.end(); ++it)
            body.insert(it.key(), it.value());
        const QByteArray json = QJsonDocument(QJsonObject { { QStringLiteral("subsonic-response"), body } })
                                    .toJson(QJsonDocument::Compact);
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
            + QByteArray::number(json.size()) + "\r\n\r\n" + json);
        socket->disconnectFromHost();
    }

    void error(QTcpSocket *socket, int code)
    {
        reply(socket,
            { { QStringLiteral("error"),
                QJsonObject { { QStringLiteral("code"), code }, { QStringLiteral("message"), QStringLiteral("fake error") } } } },
            false);
    }

    void answer(QTcpSocket *socket, const Request &r)
    {
        const QUrlQuery &q = r.query;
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
        if (r.endpoint == QLatin1String("ping"))
            return reply(socket, {});
        if (r.endpoint == QLatin1String("getScanStatus"))
            return reply(socket,
                { { QStringLiteral("scanStatus"),
                    QJsonObject { { QStringLiteral("scanning"), false }, { QStringLiteral("count"), int(songs.size()) } } } });
        if (r.endpoint == QLatin1String("search3")) {
            const int count = q.queryItemValue(QStringLiteral("songCount")).toInt();
            const int offset = q.queryItemValue(QStringLiteral("songOffset")).toInt();
            if (count > 0 && cutSearchPage >= 0 && offset / count == cutSearchPage) {
                socket->abort(); // the connection is cut: no answer at all
                return;
            }
            QJsonArray list;
            for (int i = offset; i < std::min<int>(offset + count, int(songs.size())); ++i)
                list.append(songJson(songs.at(i)));
            QJsonObject result;
            if (!list.isEmpty())
                result.insert(QStringLiteral("song"), list);
            return reply(socket, { { QStringLiteral("searchResult3"), result } });
        }
        if (r.endpoint == QLatin1String("getAlbumList2")) {
            const int size = q.queryItemValue(QStringLiteral("size")).toInt();
            const int offset = q.queryItemValue(QStringLiteral("offset")).toInt();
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
            return reply(socket, { { QStringLiteral("playlists"), result } });
        }
        if (r.endpoint == QLatin1String("getPlaylist")) {
            const QString id = q.queryItemValue(QStringLiteral("id"));
            for (const Playlist &p : playlists) {
                if (p.id != id)
                    continue;
                QJsonArray entries;
                for (const QString &songId : p.songIds)
                    for (const Song &s : songs)
                        if (s.id == songId) {
                            entries.append(songJson(s));
                            break;
                        }
                QJsonObject o { { QStringLiteral("id"), p.id }, { QStringLiteral("name"), p.name },
                    { QStringLiteral("owner"), p.owner }, { QStringLiteral("songCount"), int(entries.size()) },
                    { QStringLiteral("changed"), p.changed }, { QStringLiteral("readonly"), p.readonly } };
                if (!entries.isEmpty())
                    o.insert(QStringLiteral("entry"), entries);
                return reply(socket, { { QStringLiteral("playlist"), o } });
            }
            return error(socket, 70);
        }
        socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        socket->disconnectFromHost();
    }
};

}
