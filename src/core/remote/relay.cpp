#include "remote/relay.h"

#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QHttp1Configuration>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>

#include "remote/remote_p.h"

// RM-RELAY, RM-RESUME, RM-PREFETCH (docs/spec/remote.md). The listener, the network manager and
// every connection live on one thread of the relay's own (`Engine`); the owner's calls share only
// `Shared`, behind its mutex. Nothing here logs, and no error text of a reply is ever kept or
// shown: those carry the address, and the API key goes only in the body of a POST to the server.
namespace linuxbee::remote {

namespace {

constexpr qint64 kHeadBytes = 1024 * 1024; // RM-PREFETCH: the first MiB of a song
constexpr int kHeldSongs = 2; // RM-PREFETCH: songs whose head is held
constexpr qint64 kReplyHold = 3 * 1024 * 1024; // RM-RELAY: read from the server, not yet passed on
constexpr qint64 kWriteHold = 3 * 1024 * 1024; // RM-RELAY: passed on, not yet taken by the client
constexpr qint64 kChunk = 256 * 1024;
constexpr int kRequestBytes = 16 * 1024; // a request's head longer than this is refused
constexpr int kRequestMs = 10000; // a request's head must be whole by then
constexpr int kStallMs = 30000; // the server's silence, while the client is taking bytes
constexpr int kMaxClients = 256;
constexpr int kPauseMs = 300; // RM-RESUME: between two tries
constexpr qint64 kAnswerCap = 64 * 1024; // the most read of an answer that is not audio
constexpr int kPrefetchMs = 15000;
constexpr int kHostConnections = 16; // Qt's own limit is six per host; this only moves the edge

QString refusedWords()
{
    return QStringLiteral("Navidrome refused the key.");
}

QString unreachedWords()
{
    return QStringLiteral("The server could not be reached.");
}

// RM-PLAY (N-5b round 2): the server answered, and it no longer has the song.
QString goneWords()
{
    return QStringLiteral("The song is no longer on the server.");
}

bool sameServer(const Server &a, const Server &b)
{
    return a.key == b.key && a.address == b.address && a.apiKey == b.apiKey;
}

// What the owner's thread and the relay's thread both read and write.
struct Shared {
    struct Entry {
        Server server;
        QString songId;
        bool failed = false;
        QString words;
    };
    QMutex mutex;
    QHash<QString, Entry> tokens; // token -> its song
    QList<Server> refused; // servers that refused the key (RM-AUTH): asked nothing more
    quint16 port = 0;
    std::atomic<int> resumeMs { 15000 };

    bool isRefused(const Server &server)
    {
        QMutexLocker lock(&mutex);
        return std::any_of(refused.cbegin(), refused.cend(),
            [&server](const Server &other) { return sameServer(other, server); });
    }
    void refuse(const Server &server)
    {
        QMutexLocker lock(&mutex);
        const bool known = std::any_of(refused.cbegin(), refused.cend(),
            [&server](const Server &other) { return sameServer(other, server); });
        if (!known)
            refused.append(server);
    }
    bool find(const QString &token, Entry *out)
    {
        QMutexLocker lock(&mutex);
        const auto it = tokens.constFind(token);
        if (it == tokens.cend())
            return false;
        *out = it.value();
        return true;
    }
    void fail(const QString &token, const QString &words)
    {
        QMutexLocker lock(&mutex);
        const auto it = tokens.find(token);
        if (it == tokens.end())
            return;
        // the words of a refused key are the more useful, and stay
        if (!it->failed || words == refusedWords()) {
            it->failed = true;
            it->words = words;
        }
    }
};

// A token in an address: `/` and 32 lowercase hex digits.
bool isToken(const QByteArray &text)
{
    if (text.size() != 32)
        return false;
    return std::all_of(text.cbegin(), text.cend(),
        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

struct Span {
    bool given = false;
    qint64 from = 0;
    qint64 to = -1; // -1: to the end
};

bool digits(const QByteArray &text)
{
    return !text.isEmpty() && text.size() <= 18
        && std::all_of(text.cbegin(), text.cend(), [](char c) { return c >= '0' && c <= '9'; });
}

// `bytes=A-` or `bytes=A-B`; anything else (a suffix, several ranges, a mistake) is no range at
// all.
Span parseRange(const QByteArray &value)
{
    Span out;
    const QByteArray text = value.trimmed();
    if (!text.startsWith("bytes="))
        return out;
    const QByteArray spec = text.mid(6).trimmed();
    const qsizetype dash = spec.indexOf('-');
    if (dash <= 0)
        return out;
    const QByteArray from = spec.left(dash).trimmed();
    const QByteArray to = spec.mid(dash + 1).trimmed();
    if (!digits(from) || (!to.isEmpty() && !digits(to)))
        return out;
    out.from = from.toLongLong();
    if (!to.isEmpty()) {
        out.to = to.toLongLong();
        if (out.to < out.from)
            return Span();
    }
    out.given = true;
    return out;
}

struct ContentRange {
    bool ok = false;
    qint64 from = -1; // -1 for `bytes */N`
    qint64 to = -1;
    qint64 total = -1; // -1 for `*`
};

ContentRange parseContentRange(const QByteArray &value)
{
    ContentRange out;
    const QByteArray text = value.trimmed();
    if (!text.startsWith("bytes "))
        return out;
    const QByteArray spec = text.mid(6).trimmed();
    const qsizetype slash = spec.indexOf('/');
    if (slash <= 0)
        return out;
    const QByteArray span = spec.left(slash).trimmed();
    const QByteArray size = spec.mid(slash + 1).trimmed();
    if (size == "*")
        out.total = -1;
    else if (digits(size))
        out.total = size.toLongLong();
    else
        return out;
    if (span == "*") {
        out.ok = true;
        return out;
    }
    const qsizetype dash = span.indexOf('-');
    if (dash <= 0)
        return out;
    const QByteArray from = span.left(dash);
    const QByteArray to = span.mid(dash + 1);
    if (!digits(from) || !digits(to))
        return out;
    out.from = from.toLongLong();
    out.to = to.toLongLong();
    out.ok = out.to >= out.from;
    return out;
}

// RM-RESUME: what tells one song from another across a break: a strong ETag, else Last-Modified;
// empty when the answer has neither.
QByteArray validatorOf(const QNetworkReply *reply)
{
    const QByteArray tag = reply->rawHeader("ETag").trimmed();
    if (!tag.isEmpty() && !tag.startsWith("W/"))
        return tag;
    return reply->rawHeader("Last-Modified").trimmed();
}

// RM-RESUME: the ETag as sent, weak or strong, kept to compare at a resume. Never sent in If-Range.
QByteArray etagOf(const QNetworkReply *reply)
{
    return reply->rawHeader("ETag").trimmed();
}

// An answer that is not audio: Subsonic's JSON (or XML), or a page.
bool notAudio(const QByteArray &contentType)
{
    const QByteArray type = contentType.toLower();
    return type.contains("json") || type.contains("xml") || type.contains("html")
        || type.startsWith("text/");
}

// RM-AUTH: the code of the error in a Subsonic answer, or 0.
int subsonicError(const QByteArray &body)
{
    QJsonParseError parsed;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parsed);
    if (parsed.error != QJsonParseError::NoError || !doc.isObject())
        return 0;
    const QJsonObject error = doc.object()
                                  .value(QLatin1String("subsonic-response"))
                                  .toObject()
                                  .value(QLatin1String("error"))
                                  .toObject();
    return error.value(QLatin1String("code")).toInt(0);
}

constexpr int kSongNotFound = 70; // Subsonic: the data was not found

bool keyRefused(const QByteArray &body)
{
    const int code = subsonicError(body);
    return code >= 40 && code <= 44;
}

QByteArray reasonOf(int status)
{
    switch (status) {
    case 200:
        return "OK";
    case 206:
        return "Partial Content";
    case 400:
        return "Bad Request";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 416:
        return "Range Not Satisfiable";
    case 431:
        return "Request Header Fields Too Large";
    default:
        return "Bad Gateway";
    }
}

QByteArray number(qint64 n)
{
    return QByteArray::number(n);
}

// Qt keeps six connections per host unless a request says more.
void widen(QNetworkRequest &request)
{
    QHttp1Configuration http1;
    http1.setNumberOfConnectionsPerHost(kHostConnections);
    request.setHttp1Configuration(http1);
}

class Engine;

// One client of the relay (ffmpeg, in time): its request, and the transfer from the server that
// answers it.
class Conn : public QObject {
public:
    Conn(Engine *engine, QTcpSocket *socket);
    ~Conn() override;

    QString token;
    void closeNow();

private:
    void onClient();
    void parse(const QByteArray &head);
    void serve(const Shared::Entry &entry);
    void plain(int status, const QByteArray &extra = QByteArray());
    void sendHead(int status, const QByteArray &contentType, qint64 from, qint64 to, qint64 total,
        qint64 length);
    void ask();
    void gotHeaders();
    void gotBytes();
    void upFinished();
    void finishBad();
    void pump();
    void upEnded();
    void broke();
    void fail(const QString &words);
    void finishOk();
    void closeAfterFlush();
    void dropReply();
    void watch();

    Engine *e;
    QTcpSocket *sock;
    QByteArray in;
    bool requested = false;
    bool dead = false;
    bool done = false;

    Server server;
    QString songId;
    Span want;

    QNetworkReply *reply = nullptr;
    bool gotMeta = false;
    bool upDone = false;
    QNetworkReply::NetworkError upError = QNetworkReply::NoError;
    qint64 replyLen = -1; // the Content-Length of this reply
    qint64 replyGot = 0;
    bool bad = false; // the reply is an answer that is not audio, being read
    QByteArray badBody;
    bool paused = false; // the reply holds bytes the client has not taken

    bool headersSent = false;
    qint64 next = 0; // the next byte of the song not yet passed on
    qint64 last = -1; // the last byte to pass on; -1 when not known
    qint64 songTotal = -1; // the first answer's (or the held head's) total size; -1 when not known
    QByteArray songValidator; // its strong ETag, else Last-Modified; empty when it had neither
    QByteArray songEtag; // its ETag as sent, weak or strong; empty when it had none
    QByteArray contentType;

    bool broken = false;
    QTimer *requestTimer;
    QTimer *stallTimer;
    QTimer *deadline;
    QTimer *retry;
};

struct Head {
    Server server;
    QString songId;
    QByteArray data;
    qint64 total = 0;
    QByteArray contentType;
    QByteArray validator;
    QByteArray etag;
};

struct Pre {
    Server server;
    QString songId;
    QNetworkReply *reply = nullptr;
    QByteArray body;
    bool concluded = false;
};

class Engine : public QObject {
public:
    explicit Engine(Shared *shared)
        : shared(shared)
    {
    }

    Shared *shared;
    QNetworkAccessManager *manager = nullptr;
    QTcpServer *tcp = nullptr;
    QList<Conn *> conns;
    QList<Head> heads; // oldest first
    QList<Pre *> pres;

    bool listen(QString *error)
    {
        if (tcp)
            return true;
        if (!manager) {
            manager = new QNetworkAccessManager(this);
            manager->setProxy(QNetworkProxy::NoProxy);
        }
        tcp = new QTcpServer(this);
        // 127.0.0.1 only, never any other address: a connection to 127.0.0.2 is refused.
        if (!tcp->listen(QHostAddress::LocalHost, 0)) {
            if (error)
                *error = tcp->errorString();
            delete tcp;
            tcp = nullptr;
            return false;
        }
        {
            QMutexLocker lock(&shared->mutex);
            shared->port = tcp->serverPort();
        }
        connect(tcp, &QTcpServer::newConnection, this, [this] {
            while (tcp->hasPendingConnections()) {
                QTcpSocket *socket = tcp->nextPendingConnection();
                if (conns.size() >= kMaxClients) {
                    socket->abort();
                    delete socket;
                    continue;
                }
                conns.append(new Conn(this, socket));
            }
        });
        return true;
    }

    void forget(Conn *conn) { conns.removeAll(conn); }

    // RM-RELAY: the address was released: its transfers end, on both sides.
    void end(const QString &token)
    {
        const QList<Conn *> all = conns;
        for (Conn *conn : all) {
            if (conn->token == token)
                conn->closeNow();
        }
    }

    const Head *head(const Server &server, const QString &songId) const
    {
        for (const Head &held : heads) {
            if (held.songId == songId && sameServer(held.server, server))
                return &held;
        }
        return nullptr;
    }

    // RM-PREFETCH
    void prefetch(const Server &server, const QString &songId)
    {
        if (!tcp || shared->isRefused(server) || head(server, songId))
            return;
        for (const Pre *held : std::as_const(pres)) {
            if (held->songId == songId && sameServer(held->server, server))
                return;
        }
        QNetworkRequest request
            = detail::buildRequest(server.address, QStringLiteral("stream"), kPrefetchMs);
        request.setRawHeader("Accept-Encoding", "identity");
        widen(request);
        request.setRawHeader("Range", "bytes=0-" + number(kHeadBytes - 1));
        const QByteArray body = detail::formBody(server.apiKey,
            { { QStringLiteral("id"), songId },
                { QStringLiteral("format"), QStringLiteral("raw") } });
        auto *pre = new Pre;
        pre->server = server;
        pre->songId = songId;
        pre->reply = manager->post(request, body);
        pres.append(pre);
        connect(pre->reply, &QNetworkReply::readyRead, this, [this, pre] {
            if (pre->concluded)
                return;
            pre->body += pre->reply->readAll();
            const int status
                = pre->reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool audio = (status == 200 || status == 206)
                && !notAudio(pre->reply->header(QNetworkRequest::ContentTypeHeader).toByteArray());
            if (pre->body.size() >= (audio ? kHeadBytes : kAnswerCap))
                conclude(pre);
        });
        connect(pre->reply, &QNetworkReply::finished, this, [this, pre] { conclude(pre); });
    }

    // The answer to a prefetch is whole, or past what is wanted of it: hold its head, or nothing.
    void conclude(Pre *pre)
    {
        if (pre->concluded)
            return;
        pre->concluded = true;
        QNetworkReply *reply = pre->reply;
        pre->body += reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray type = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
        const ContentRange range = parseContentRange(reply->rawHeader("Content-Range"));
        const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
        const QByteArray validator = validatorOf(reply);
        const QByteArray etag = etagOf(reply);
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        pres.removeAll(pre);
        const bool audio = (status == 200 || status == 206) && !notAudio(type);
        if (!audio) {
            if (keyRefused(pre->body))
                shared->refuse(pre->server);
        } else {
            qint64 total = -1;
            bool starts = true;
            if (status == 206) {
                total = range.ok ? range.total : -1;
                starts = range.ok && range.from == 0;
            } else if (length.isValid()) {
                total = length.toLongLong();
            }
            const QByteArray data = pre->body.left(kHeadBytes);
            if (starts && total > 0 && data.size() == std::min(total, kHeadBytes)) {
                for (qsizetype i = heads.size() - 1; i >= 0; --i) {
                    if (heads.at(i).songId == pre->songId
                        && sameServer(heads.at(i).server, pre->server))
                        heads.removeAt(i);
                }
                heads.append(Head { pre->server, pre->songId, data, total, type, validator, etag });
                while (heads.size() > kHeldSongs)
                    heads.removeFirst();
            }
        }
        delete pre;
    }

    // Everything on this thread ends here: its timers must be stopped on it.
    void shutdown()
    {
        const QList<Conn *> all = conns;
        for (Conn *conn : all)
            conn->closeNow();
        const QList<Pre *> prefetches = pres;
        for (Pre *pre : prefetches) {
            pre->reply->disconnect(this);
            pre->reply->abort();
            pre->reply->deleteLater();
            delete pre;
        }
        pres.clear();
        heads.clear();
        if (tcp) {
            tcp->close();
            delete tcp;
            tcp = nullptr;
        }
        delete manager;
        manager = nullptr;
    }
};

Conn::Conn(Engine *engine, QTcpSocket *socket)
    : QObject(engine)
    , e(engine)
    , sock(socket)
{
    sock->setParent(this);
    requestTimer = new QTimer(this);
    requestTimer->setSingleShot(true);
    requestTimer->setInterval(kRequestMs);
    stallTimer = new QTimer(this);
    stallTimer->setSingleShot(true);
    stallTimer->setInterval(kStallMs);
    // RM-RESUME: a precise timer, so that the time set is never cut short.
    deadline = new QTimer(this);
    deadline->setSingleShot(true);
    deadline->setTimerType(Qt::PreciseTimer);
    retry = new QTimer(this);
    retry->setSingleShot(true);
    retry->setTimerType(Qt::PreciseTimer);
    retry->setInterval(kPauseMs);
    connect(requestTimer, &QTimer::timeout, this, [this] { closeNow(); });
    connect(stallTimer, &QTimer::timeout, this, [this] {
        if (!dead && !done && reply)
            broke();
    });
    connect(deadline, &QTimer::timeout, this, [this] {
        if (!dead && !done && broken)
            fail(unreachedWords());
    });
    connect(retry, &QTimer::timeout, this, [this] {
        if (!dead && !done && broken && deadline->isActive())
            ask();
    });
    connect(sock, &QTcpSocket::readyRead, this, [this] { onClient(); });
    connect(sock, &QTcpSocket::bytesWritten, this, [this] { pump(); });
    connect(sock, &QTcpSocket::disconnected, this, [this] { closeNow(); });
    connect(sock, &QAbstractSocket::errorOccurred, this, [this] { closeNow(); });
    requestTimer->start();
    if (sock->bytesAvailable() > 0)
        onClient();
}

Conn::~Conn()
{
    dropReply();
}

void Conn::closeNow()
{
    if (dead)
        return;
    dead = true;
    dropReply();
    requestTimer->stop();
    stallTimer->stop();
    deadline->stop();
    retry->stop();
    sock->disconnect(this);
    sock->abort();
    e->forget(this);
    deleteLater();
}

void Conn::dropReply()
{
    if (!reply)
        return;
    QNetworkReply *old = reply;
    reply = nullptr;
    old->disconnect(this);
    old->abort();
    old->deleteLater();
    gotMeta = false;
    upDone = false;
    bad = false;
    paused = false;
}

void Conn::onClient()
{
    if (dead)
        return;
    if (requested) {
        sock->readAll(); // nothing after the request's head is read
        return;
    }
    in += sock->readAll();
    const qsizetype end = in.indexOf("\r\n\r\n");
    if (end < 0) {
        if (in.size() > kRequestBytes)
            plain(431);
        return;
    }
    if (end > kRequestBytes) {
        plain(431);
        return;
    }
    requested = true;
    requestTimer->stop();
    parse(in.left(end));
    in.clear();
}

void Conn::parse(const QByteArray &head)
{
    const QList<QByteArray> lines = head.split('\n');
    const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
    if (first.size() != 3 || !first.at(2).startsWith("HTTP/1.")) {
        plain(400);
        return;
    }
    int ranges = 0;
    QByteArray rangeValue;
    for (qsizetype i = 1; i < lines.size(); ++i) {
        const qsizetype colon = lines.at(i).indexOf(':');
        if (colon <= 0)
            continue;
        if (lines.at(i).left(colon).trimmed().toLower() == "range") {
            ++ranges;
            rangeValue = lines.at(i).mid(colon + 1);
        }
    }
    if (ranges == 1)
        want = parseRange(rangeValue);
    // RM-RELAY: the path is exactly `/<a live token>`; anything else is a 404 and asks the server
    // nothing.
    const QByteArray target = first.at(1);
    Shared::Entry entry;
    const QByteArray text = target.startsWith('/') ? target.mid(1) : QByteArray();
    if (!isToken(text) || !e->shared->find(QString::fromLatin1(text), &entry)) {
        plain(404);
        return;
    }
    token = QString::fromLatin1(text);
    if (first.at(0) != "GET") {
        plain(405, "Allow: GET\r\n");
        return;
    }
    serve(entry);
}

void Conn::plain(int status, const QByteArray &extra)
{
    if (sock->state() == QAbstractSocket::ConnectedState && !headersSent) {
        headersSent = true;
        sock->write("HTTP/1.1 " + number(status) + ' ' + reasonOf(status) + "\r\n" + extra
            + "Content-Length: 0\r\nConnection: close\r\n\r\n");
    }
    closeAfterFlush();
}

void Conn::sendHead(
    int status, const QByteArray &type, qint64 from, qint64 to, qint64 total, qint64 length)
{
    QByteArray text = "HTTP/1.1 " + number(status) + ' ' + reasonOf(status) + "\r\n";
    if (!type.isEmpty() && status != 416)
        text += "Content-Type: " + type + "\r\n";
    text += "Accept-Ranges: bytes\r\n";
    if (status == 416)
        text += "Content-Range: bytes */" + (total >= 0 ? number(total) : QByteArray("*")) + "\r\n";
    else if (status == 206)
        text += "Content-Range: bytes " + number(from) + '-' + number(to) + '/'
            + (total >= 0 ? number(total) : QByteArray("*")) + "\r\n";
    if (length >= 0)
        text += "Content-Length: " + number(length) + "\r\n";
    text += "Connection: close\r\n\r\n";
    headersSent = true;
    sock->write(text);
}

void Conn::serve(const Shared::Entry &entry)
{
    server = entry.server;
    songId = entry.songId;
    if (entry.failed || !detail::addressProblem(server.address).isEmpty()) {
        plain(502);
        return;
    }
    if (e->shared->isRefused(server)) {
        e->shared->fail(token, refusedWords());
        plain(502);
        return;
    }
    next = want.given ? want.from : 0;
    // RM-PREFETCH: a request that starts within the held head is answered from it at once.
    if (const Head *held = e->head(server, songId)) {
        const qint64 total = held->total;
        const qint64 from = want.given ? want.from : 0;
        const qint64 to = (want.given && want.to >= 0) ? std::min(want.to, total - 1) : total - 1;
        if (from >= total || from > to) {
            sendHead(416, QByteArray(), 0, 0, total, 0);
            finishOk();
            return;
        }
        if (from < held->data.size()) {
            contentType = held->contentType;
            songTotal = held->total;
            songValidator = held->validator;
            songEtag = held->etag;
            next = from;
            last = to;
            sendHead(want.given ? 206 : 200, contentType, from, to, total, to - from + 1);
            const qint64 stop = std::min<qint64>(to + 1, held->data.size());
            const QByteArray part = held->data.mid(from, stop - from);
            sock->write(part);
            next += part.size();
            if (next > last)
                finishOk();
            else
                ask(); // the rest, from the byte after the head
            return;
        }
    }
    ask();
}

// One request to the server: the first, a retry after a break, or the rest after a held head.
void Conn::ask()
{
    if (dead || done)
        return;
    if (e->shared->isRefused(server)) { // RM-AUTH
        fail(refusedWords());
        return;
    }
    dropReply();
    QNetworkRequest request = detail::buildRequest(server.address, QStringLiteral("stream"), 0);
    request.setRawHeader("Accept-Encoding", "identity");
    widen(request);
    // RM-RESUME: every ask after the client's answer has begun (a break, even before the first
    // byte, or the rest after a held head) is a `Range` from the next byte, and `If-Range` when the
    // first answer had a validator.
    if (want.given || next > 0 || headersSent) {
        QByteArray range = "bytes=" + number(next) + '-';
        if (want.given && want.to >= 0)
            range += number(want.to);
        request.setRawHeader("Range", range);
    }
    if (!songValidator.isEmpty())
        request.setRawHeader("If-Range", songValidator);
    // RM-AUTH: the key is in the body of the POST, in no address.
    const QByteArray body = detail::formBody(server.apiKey,
        { { QStringLiteral("id"), songId }, { QStringLiteral("format"), QStringLiteral("raw") } });
    reply = e->manager->post(request, body);
    reply->setReadBufferSize(kReplyHold);
    replyLen = -1;
    replyGot = 0;
    connect(reply, &QNetworkReply::metaDataChanged, this, [this] { gotHeaders(); });
    connect(reply, &QNetworkReply::readyRead, this, [this] { gotBytes(); });
    connect(reply, &QNetworkReply::finished, this, [this] { upFinished(); });
    watch();
}

void Conn::gotHeaders()
{
    if (dead || done || !reply || gotMeta)
        return;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0)
        return;
    gotMeta = true;
    // Qt 6.12: a read-buffer size set right after post() does not reach the HTTP thread; set it
    // again.
    reply->setReadBufferSize(kReplyHold);
    const QByteArray type = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
    const ContentRange range = parseContentRange(reply->rawHeader("Content-Range"));
    const QVariant length = reply->header(QNetworkRequest::ContentLengthHeader);
    replyLen = length.isValid() ? length.toLongLong() : -1;
    const bool audio = (status == 200 || status == 206) && !notAudio(type);
    const bool continuation = headersSent;

    if (status == 416 && !continuation) {
        // RM-RELAY: a range past the end is passed back, that read ends and the address stays open.
        dropReply();
        sendHead(416, QByteArray(), 0, 0, range.ok ? range.total : -1, 0);
        finishOk();
        return;
    }
    if (!audio) {
        if (!type.toLower().contains("json")) {
            fail(unreachedWords());
            return;
        }
        bad = true; // Subsonic's JSON: read it, for its code
        badBody.clear();
        gotBytes();
        return;
    }
    if (continuation) {
        // RM-RESUME: what is passed on after the bytes already sent is the same song: a 206 from
        // the next byte, of the same total, with the same validator. Anything else is never spliced
        // on.
        if (status != 206 || !range.ok || range.from != next || range.total != songTotal
            || validatorOf(reply) != songValidator || etagOf(reply) != songEtag) {
            fail(unreachedWords());
            return;
        }
        if (last < 0)
            last = range.to;
    } else {
        qint64 from = 0, to = -1, total = -1;
        if (status == 206) {
            if (!range.ok || range.from < 0) {
                fail(unreachedWords());
                return;
            }
            from = range.from;
            to = range.to;
            total = range.total;
        } else {
            if (want.given && want.from > 0) { // the server did not honour the Range
                fail(unreachedWords());
                return;
            }
            if (replyLen >= 0) {
                to = replyLen - 1;
                total = replyLen;
            }
        }
        next = from;
        last = to;
        contentType = type;
        songTotal = total;
        songValidator = validatorOf(reply);
        songEtag = etagOf(reply);
        if (want.given && to >= 0)
            sendHead(206, type, from, to, total, to - from + 1);
        else
            sendHead(200, type, from, to, total, replyLen >= 0 ? replyLen : -1);
    }
    pump();
}

void Conn::gotBytes()
{
    if (dead || done || !reply)
        return;
    if (bad) {
        badBody += reply->readAll();
        if (badBody.size() > kAnswerCap)
            finishBad();
        return;
    }
    pump();
}

void Conn::upFinished()
{
    if (dead || done || !reply)
        return;
    upDone = true;
    upError = reply->error();
    if (!gotMeta)
        gotHeaders();
    if (dead || done || !reply)
        return;
    if (!gotMeta) { // refused, or cut before any answer: a break (RM-RESUME)
        broke();
        return;
    }
    if (bad) {
        badBody += reply->readAll();
        finishBad();
        return;
    }
    pump();
}

// An answer that is not audio has been read: RM-RELAY's refusals.
void Conn::finishBad()
{
    const bool refused = keyRefused(badBody);
    if (refused)
        e->shared->refuse(server);
    // RM-PLAY (round 2): the server's error 70 is its answer that the song is gone, which is not
    // "could not be reached" and not a refusal of the key.
    const bool gone = !refused && subsonicError(badBody) == kSongNotFound;
    fail(refused ? refusedWords() : gone ? goneWords() : unreachedWords());
}

// Pass on what the server has given, as far as the client takes it (RM-RELAY, at most 8 MiB held).
void Conn::pump()
{
    if (dead || done || !reply || !gotMeta || bad)
        return;
    while (reply->bytesAvailable() > 0 && sock->bytesToWrite() < kWriteHold) {
        if (last >= 0 && next > last) {
            finishOk(); // the server gave more than was asked
            return;
        }
        qint64 wanted = std::min<qint64>(reply->bytesAvailable(), kChunk);
        if (last >= 0)
            wanted = std::min(wanted, last - next + 1);
        const QByteArray bytes = reply->read(wanted);
        if (bytes.isEmpty())
            break;
        sock->write(bytes);
        next += bytes.size();
        replyGot += bytes.size();
        if (broken) { // bytes flow again: the break is over
            broken = false;
            deadline->stop();
        }
    }
    if (last >= 0 && next > last) {
        finishOk();
        return;
    }
    paused = reply->bytesAvailable() > 0;
    if (!paused && upDone) {
        upEnded();
        return;
    }
    watch();
}

// The server's answer is over, and everything it gave has been passed on.
void Conn::upEnded()
{
    const bool whole = upError == QNetworkReply::NoError && (replyLen < 0 || replyGot == replyLen);
    dropReply();
    if (!whole || (last >= 0 && next <= last)) {
        broke();
        return;
    }
    finishOk();
}

// RM-RESUME: a break. Ask again from the next byte until the resume time has passed since the
// break.
void Conn::broke()
{
    if (dead || done)
        return;
    dropReply();
    stallTimer->stop();
    if (!broken) {
        broken = true;
        deadline->start(e->shared->resumeMs.load());
    }
    retry->start();
}

void Conn::watch()
{
    // the server's silence is bounded while the client is taking bytes; not while it holds them
    // back
    if (reply && !upDone && !paused)
        stallTimer->start();
    else
        stallTimer->stop();
}

void Conn::fail(const QString &words)
{
    if (dead || done)
        return;
    e->shared->fail(token, words);
    if (headersSent) {
        // the client's answer ends before its length
        closeAfterFlush();
    } else {
        plain(502);
    }
}

void Conn::finishOk()
{
    if (dead || done)
        return;
    closeAfterFlush();
}

void Conn::closeAfterFlush()
{
    if (dead || done)
        return;
    done = true;
    dropReply();
    requestTimer->stop();
    stallTimer->stop();
    deadline->stop();
    retry->stop();
    if (sock->state() == QAbstractSocket::UnconnectedState) {
        closeNow();
        return;
    }
    sock->disconnectFromHost(); // closes once what was written is taken
}

}

// ---------------------------------------------------------------------------------------------

struct Relay::Private {
    Shared shared;
    QThread thread;
    Engine *engine = nullptr; // lives on `thread`
};

Relay::Relay(QObject *parent)
    : QObject(parent)
    , d(new Private)
{
    d->thread.setObjectName(QStringLiteral("relay"));
    d->engine = new Engine(&d->shared);
    d->engine->moveToThread(&d->thread);
    d->thread.start();
}

Relay::~Relay()
{
    Engine *engine = d->engine;
    QMetaObject::invokeMethod(
        engine,
        [engine] {
            engine->shutdown();
            engine->deleteLater();
        },
        Qt::BlockingQueuedConnection);
    d->thread.quit();
    d->thread.wait();
    delete d;
}

bool Relay::listen(QString *error)
{
    bool ok = false;
    QString words;
    Engine *engine = d->engine;
    QMetaObject::invokeMethod(
        engine, [engine, &ok, &words] { ok = engine->listen(&words); },
        Qt::BlockingQueuedConnection);
    if (!ok && error)
        *error = words;
    return ok;
}

quint16 Relay::port() const
{
    QMutexLocker lock(&d->shared.mutex);
    return d->shared.port;
}

namespace {

QString tokenOf(const QString &address)
{
    const QString path = QUrl(address).path();
    return path.startsWith(QLatin1Char('/')) ? path.mid(1) : QString();
}

}

QString Relay::open(const Server &server, const QString &songId)
{
    if (songId.isEmpty() || !detail::addressProblem(server.address).isEmpty())
        return { };
    if (d->shared.isRefused(server)) // RM-AUTH
        return { };
    QMutexLocker lock(&d->shared.mutex);
    if (d->shared.port == 0)
        return { };
    QString token;
    do {
        quint32 words[4];
        QRandomGenerator::system()->fillRange(words);
        token = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(words), sizeof words).toHex());
    } while (d->shared.tokens.contains(token));
    d->shared.tokens.insert(token, Shared::Entry { server, songId, false, QString() });
    return QStringLiteral("http://127.0.0.1:%1/%2").arg(d->shared.port).arg(token);
}

void Relay::release(const QString &address)
{
    const QString token = tokenOf(address);
    {
        QMutexLocker lock(&d->shared.mutex);
        if (d->shared.tokens.remove(token) == 0)
            return;
    }
    Engine *engine = d->engine;
    QMetaObject::invokeMethod(
        engine, [engine, token] { engine->end(token); }, Qt::QueuedConnection);
}

Relay::State Relay::state(const QString &address) const
{
    Shared::Entry entry;
    if (!d->shared.find(tokenOf(address), &entry))
        return State::Unknown;
    return entry.failed ? State::Failed : State::Open;
}

QString Relay::failure(const QString &address) const
{
    Shared::Entry entry;
    if (!d->shared.find(tokenOf(address), &entry) || !entry.failed)
        return { };
    return entry.words;
}

bool Relay::refused(const Server &server) const
{
    return d->shared.isRefused(server);
}

void Relay::prefetch(const Server &server, const QString &songId)
{
    if (songId.isEmpty() || !detail::addressProblem(server.address).isEmpty()
        || d->shared.isRefused(server))
        return;
    Engine *engine = d->engine;
    QMetaObject::invokeMethod(
        engine, [engine, server, songId] { engine->prefetch(server, songId); },
        Qt::QueuedConnection);
}

void Relay::setResumeMs(int ms)
{
    d->shared.resumeMs.store(ms < 0 ? 0 : ms);
}

}
