#include "remote/servers.h"

#include "remote/remote_p.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QTimer>
#include <QUuid>

#include <algorithm>

// RM-KEYS, RM-SAVE, RM-CHECK: docs/spec/remote.md. The API key goes to the key store and nowhere
// else: not to the settings, not to a message (RM-SECRET), and the settings hold only the name the
// key store knows it by.
namespace linuxbee::remote {

namespace {

const QString serversGroup = QStringLiteral("remote/servers");
const QString nextNumberKey = QStringLiteral("remote/nextServer");
const QString addressKey = QStringLiteral("address");
const QString entryKey = QStringLiteral("keyring");
const QString stateKey = QStringLiteral("state");
const QString checkedText = QStringLiteral("checked");
const QString refusedText = QStringLiteral("refused");

// "n12" is 12; anything else is 0.
int numberOf(const QString &serverKey)
{
    if (!serverKey.startsWith(QLatin1Char('n')))
        return 0;
    bool ok = false;
    const int number = serverKey.mid(1).toInt(&ok);
    return ok && number > 0 ? number : 0;
}

// RM-SAVE round 2: one entry per address. Scheme and host without case, the port with its default
// filled in, the path with every trailing "/" removed (QUrl::StripTrailingSlash keeps a lone "/",
// so it is done by hand).
QString addressIdentity(const QUrl &address)
{
    const QString scheme = address.scheme().toLower();
    const int fallbackPort = scheme == QLatin1String("https") ? 443 : 80;
    QString path = address.path(QUrl::FullyEncoded);
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    return QStringLiteral("%1://%2:%3%4")
        .arg(scheme, address.host(QUrl::FullyEncoded).toLower())
        .arg(address.port(fallbackPort))
        .arg(path);
}

// RM-SAVE (N2L): every segment of the path, as decoded, holds only ASCII letters, digits and
// - . _ ~, and none holds the API key (in any case, when one was given). Empty parts are skipped,
// so a trailing slash and a doubled one pass.
bool pathIsPlain(const QUrl &address, const QString &apiKey)
{
    const QStringList parts = address.path(QUrl::FullyDecoded).split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty())
            continue;
        for (const QChar c : part) {
            const char16_t u = c.unicode();
            const bool plain = (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z')
                || (u >= u'0' && u <= u'9') || u == u'-' || u == u'.' || u == u'_' || u == u'~';
            if (!plain)
                return false;
        }
        if (!apiKey.isEmpty() && part.contains(apiKey, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

// The key store's words as it gave them, ended by a full stop when they have none.
QString withStop(const QString &words)
{
    if (words.isEmpty())
        return QStringLiteral("the key store refused it.");
    return words.endsWith(QLatin1Char('.')) ? words : words + QLatin1Char('.');
}

}

// RM-PLAY (N-5b round 2): the one object that says a list changed.
ServerListChanges *serverListChanges()
{
    static ServerListChanges one;
    return &one;
}

ServerList::ServerList(QSettings *settings, KeyStore *keys)
    : m_settings(settings)
    , m_keys(keys)
{
}

QList<ServerEntry> ServerList::servers() const
{
    QList<ServerEntry> found;
    m_settings->beginGroup(serversGroup);
    const QStringList names = m_settings->childGroups();
    for (const QString &name : names) {
        if (numberOf(name) == 0)
            continue;
        m_settings->beginGroup(name);
        ServerEntry entry;
        entry.key = name;
        entry.address = QUrl(m_settings->value(addressKey).toString());
        entry.keyringEntry = m_settings->value(entryKey).toString();
        // RM-STATE: absent, or any text but the two below, is not checked.
        const QString stateText = m_settings->value(stateKey).toString();
        if (stateText == checkedText)
            entry.state = ServerEntry::State::Checked;
        else if (stateText == refusedText)
            entry.state = ServerEntry::State::Refused;
        m_settings->endGroup();
        // An entry with no address or no key store name is not a server that can be reached.
        if (entry.address.isValid() && !entry.address.isEmpty() && !entry.keyringEntry.isEmpty())
            found.append(entry);
    }
    m_settings->endGroup();
    // In the order added: the numbers only grow.
    std::sort(found.begin(), found.end(), [](const ServerEntry &a, const ServerEntry &b) {
        return numberOf(a.key) < numberOf(b.key);
    });
    return found;
}

QString ServerList::add(const QUrl &address, const QString &apiKey, ServerEntry *added)
{
    // RM-SAVE, in order, and nothing kept on a refusal.
    // 1. a valid http or https address that RM-HTTP allows.
    if (!address.isValid())
        return QStringLiteral("The address of Navidrome is not an http or https address.");
    const QString problem = detail::httpProblem(address);
    if (!problem.isEmpty())
        return problem;
    // (round 2) no user name, password, query or fragment: each would be kept in the settings and
    // shown in the list as typed. The words never repeat what was typed.
    if (!address.userInfo().isEmpty() || address.authority().contains(QLatin1Char('@'))
        || address.hasQuery() || address.hasFragment())
        return QStringLiteral(
            "The address of Navidrome must not hold a user name, a password, a query or a "
            "fragment.");
    // (N2L) the path holds only letters, digits and - . _ ~ between its slashes (as decoded), and
    // never the API key, in any case. The words never repeat what was typed.
    if (!pathIsPlain(address, apiKey))
        return QStringLiteral(
            "The address of Navidrome has a path with something in it that an address's path "
            "may not hold (only letters, digits and - . _ ~ between slashes, and never the key).");
    // (round 2) one entry per address.
    const QString identity = addressIdentity(address);
    const QList<ServerEntry> listed = servers();
    for (const ServerEntry &entry : listed) {
        if (addressIdentity(entry.address) == identity)
            return QStringLiteral("That address of Navidrome is already in the list.");
    }
    // 2. an API key was given.
    if (apiKey.isEmpty())
        return QStringLiteral("An API key is needed.");
    // 3. the key store takes the key.
    const QString unavailable = m_keys->unavailableReason();
    if (!unavailable.isEmpty())
        return QStringLiteral("The keys cannot be kept: %1").arg(unavailable);

    // The next number is never one used: it is kept in the settings, and it is also past every
    // server the list holds now.
    int number = std::max(1, m_settings->value(nextNumberKey, 1).toInt());
    const QList<ServerEntry> held = servers();
    for (const ServerEntry &entry : held)
        number = std::max(number, numberOf(entry.key) + 1);
    ServerEntry entry;
    entry.key = QStringLiteral("n%1").arg(number);
    entry.address = address;
    // The name carries a random part, so that two settings files over one keyring never meet.
    entry.keyringEntry = QStringLiteral("navidrome-%1-%2")
                             .arg(entry.key, QUuid::createUuid().toString(QUuid::Id128).left(12));

    QString error;
    if (!m_keys->write(entry.keyringEntry, apiKey, &error))
        return QStringLiteral("The key could not be kept: %1").arg(withStop(error));

    m_settings->beginGroup(serversGroup + QLatin1Char('/') + entry.key);
    m_settings->setValue(addressKey, address.toString(QUrl::FullyEncoded));
    m_settings->setValue(entryKey, entry.keyringEntry);
    m_settings->endGroup();
    m_settings->setValue(nextNumberKey, number + 1);
    m_settings->sync();
    if (m_settings->status() != QSettings::NoError) {
        // The entry did not reach the settings: take the key back out, and keep nothing.
        m_settings->remove(serversGroup + QLatin1Char('/') + entry.key);
        m_settings->setValue(nextNumberKey, number);
        QString ignored;
        m_keys->remove(entry.keyringEntry, &ignored);
        return QStringLiteral("The settings could not be written.");
    }
    if (added)
        *added = entry;
    emit serverListChanges() -> changed();
    return { };
}

QString ServerList::remove(const QString &serverKey)
{
    const QList<ServerEntry> held = servers();
    const auto found = std::find_if(held.cbegin(), held.cend(),
        [&serverKey](const ServerEntry &entry) { return entry.key == serverKey; });
    if (found == held.cend())
        return QStringLiteral("No such server.");
    // The key first: a refusal leaves the server listed, so that no key is left with no name.
    QString error;
    if (!m_keys->remove(found->keyringEntry, &error))
        return QStringLiteral("The key could not be removed: %1").arg(withStop(error));
    m_settings->remove(serversGroup + QLatin1Char('/') + serverKey);
    m_settings->sync();
    emit serverListChanges() -> changed();
    return { };
}

QString ServerList::setState(const QString &serverKey, ServerEntry::State state)
{
    // RM-STATE: kept in the settings, per server; absent means not checked.
    const QList<ServerEntry> held = servers();
    const auto found = std::find_if(held.cbegin(), held.cend(),
        [&serverKey](const ServerEntry &entry) { return entry.key == serverKey; });
    if (found == held.cend())
        return QStringLiteral("No such server.");
    const QString path = serversGroup + QLatin1Char('/') + serverKey + QLatin1Char('/') + stateKey;
    if (state == ServerEntry::State::NotChecked)
        m_settings->remove(path);
    else
        m_settings->setValue(
            path, state == ServerEntry::State::Checked ? checkedText : refusedText);
    m_settings->sync();
    if (m_settings->status() != QSettings::NoError)
        return QStringLiteral("The settings could not be written.");
    return { };
}

std::optional<Server> ServerList::server(const QString &serverKey, QString *error) const
{
    const QList<ServerEntry> held = servers();
    const auto found = std::find_if(held.cbegin(), held.cend(),
        [&serverKey](const ServerEntry &entry) { return entry.key == serverKey; });
    if (found == held.cend()) {
        if (error)
            *error = QStringLiteral("No such server.");
        return std::nullopt;
    }
    const std::optional<QString> secret = m_keys->read(found->keyringEntry, error);
    if (!secret)
        return std::nullopt;
    return Server { found->key, found->address, *secret };
}

// ---------------------------------------------------------------------------------------------
// The check

struct Check::Private {
    Check *owner = nullptr;
    Server server;
    int timeoutMs = 10000;
    bool running = false;
    bool timedOut = false;
    bool unreachable = false; // RM-CHECK round 2: no connection, or no answer in time
    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;

    static QString refusedWords() { return QStringLiteral("Navidrome refused the key."); }
    static QString silentWords() { return QStringLiteral("Navidrome did not answer."); }

    void end(bool ok, bool keyRefused, const QString &words, bool noAnswer = false)
    {
        running = false;
        unreachable = noAnswer;
        emit owner->finished(ok, keyRefused, words);
    }
    void endQueued(bool ok, bool keyRefused, const QString &words)
    {
        QPointer<Check> guard(owner);
        QMetaObject::invokeMethod(
            owner,
            [this, guard, ok, keyRefused, words] {
                if (guard)
                    end(ok, keyRefused, words);
            },
            Qt::QueuedConnection);
    }
    void ask();
};

void Check::Private::ask()
{
    const QNetworkRequest request
        = detail::buildRequest(server.address, QStringLiteral("ping"), timeoutMs);
    timedOut = false;
    unreachable = false;
    // RM-REACH: two facts for the window, as properties of the Check: Navidrome answered, or a
    // gateway said it could not reach it. Neither is set by a page of something else.
    owner->setProperty("answered", false);
    owner->setProperty("gateway", false);
    QNetworkReply *r = network.post(request, detail::formBody(server.apiKey, { }));
    reply = r;
    // RM-TIMEOUT: one shot for the whole answer, however the bytes come.
    auto *whole = new QTimer(r);
    whole->setSingleShot(true);
    QObject::connect(whole, &QTimer::timeout, r, [this, r] {
        timedOut = true;
        r->abort();
    });
    whole->start(timeoutMs);
    // Nothing the server sends is read past a small answer: a ping's is a few hundred bytes.
    QObject::connect(r, &QNetworkReply::downloadProgress, r, [this, r](qint64 got, qint64 total) {
        if (got > 1024 * 1024 || total > 1024 * 1024) {
            timedOut = true; // said as no answer
            r->abort();
        }
    });
    QObject::connect(r, &QNetworkReply::finished, owner, [this, r] {
        r->deleteLater();
        if (reply == r)
            reply.clear();
        if (!running)
            return;
        if (timedOut)
            return end(false, false, silentWords(), true);
        const QVariant statusAttribute = r->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        // No HTTP status at all: no connection was made, or it ended before any answer.
        if (!statusAttribute.isValid())
            return end(false, false, silentWords(), true);
        const int httpStatus = statusAttribute.toInt();
        const QByteArray body = r->read(1024 * 1024);
        QJsonParseError parsed;
        const QJsonDocument document = QJsonDocument::fromJson(body, &parsed);
        const QJsonObject top
            = document.object().value(QStringLiteral("subsonic-response")).toObject();
        const bool navidrome = parsed.error == QJsonParseError::NoError && !top.isEmpty();
        owner->setProperty("answered", navidrome);
        owner->setProperty("gateway", !navidrome && httpStatus >= 502 && httpStatus <= 504);
        if (navidrome) {
            const QString status = top.value(QStringLiteral("status")).toString();
            if (status == QLatin1String("ok") && r->error() == QNetworkReply::NoError) {
                const QString version = top.value(QStringLiteral("serverVersion")).toString();
                return end(true, false,
                    version.isEmpty() ? QStringLiteral("Navidrome answered.")
                                      : QStringLiteral("Navidrome %1 answered.").arg(version));
            }
            if (status == QLatin1String("failed")) {
                const int code = top.value(QStringLiteral("error"))
                                     .toObject()
                                     .value(QStringLiteral("code"))
                                     .toInt();
                // RM-AUTH: 40 to 44 are a key, or a way of signing in, that is not taken.
                if (code >= 40 && code <= 44)
                    return end(false, true, refusedWords());
            }
        }
        // RM-CHECK round 2: an answer that is not Subsonic's, or that cannot be read, is said as
        // what it is; the server's own words are not repeated.
        if (httpStatus < 200 || httpStatus > 299)
            return end(
                false, false, QStringLiteral("Navidrome answered with HTTP %1.").arg(httpStatus));
        end(false, false, QStringLiteral("Navidrome gave an answer linuxBee could not read."));
    });
}

Check::Check(const Server &server, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->owner = this;
    d->server = server;
    // Whatever the system says, nothing goes through a proxy.
    d->network.setProxy(QNetworkProxy::NoProxy);
}

Check::~Check()
{
    d->running = false;
    if (d->reply) {
        d->reply->disconnect();
        d->reply->abort();
    }
}

bool Check::unreachable() const
{
    return d->unreachable;
}

void Check::setTimeoutMs(int ms)
{
    if (ms > 0)
        d->timeoutMs = ms;
}

void Check::start()
{
    if (d->running)
        return;
    d->running = true;
    // RM-ONLY and RM-HTTP: judged before any connection.
    const QString problem = detail::addressProblem(d->server.address);
    if (!problem.isEmpty())
        return d->endQueued(false, false, problem);
    // The request is made from the event loop, so that finished() never comes from in here.
    QPointer<Check> guard(this);
    QMetaObject::invokeMethod(
        this,
        [this, guard] {
            if (guard && d->running)
                d->ask();
        },
        Qt::QueuedConnection);
}

}
