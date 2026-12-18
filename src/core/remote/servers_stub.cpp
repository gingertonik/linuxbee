#include "remote/servers.h"

// N-2 stub: the builder replaces this file (RM-KEYS, RM-SAVE, RM-CHECK).
namespace linuxbee::remote {

ServerList::ServerList(QSettings *settings, KeyStore *keys)
    : m_settings(settings)
    , m_keys(keys)
{
}

QList<ServerEntry> ServerList::servers() const
{
    (void)m_settings; // read, so that no compiler calls them unused
    (void)m_keys;
    return { };
}

QString ServerList::add(const QUrl &, const QString &, ServerEntry *)
{
    return QStringLiteral("N-2 stub");
}

QString ServerList::remove(const QString &)
{
    return QStringLiteral("N-2 stub");
}

std::optional<Server> ServerList::server(const QString &, QString *) const
{
    return std::nullopt;
}

struct Check::Private { };

Check::Check(const Server &, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
}

Check::~Check() = default;

void Check::setTimeoutMs(int)
{
}

void Check::start()
{
    QMetaObject::invokeMethod(
        this, [this] { emit finished(false, false, QStringLiteral("N-2 stub")); },
        Qt::QueuedConnection);
}

}
