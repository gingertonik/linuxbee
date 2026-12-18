#include "preferences/navidromepage.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>

#include "remote/remote.h"

// RM-PAGE: docs/spec/remote.md. Adding and removing take effect at once, so the page keeps
// nothing for apply(). The API key is read from its field, handed to the check and to the server
// list, and never put anywhere else: not into the status line, not into a log (RM-SECRET).
namespace linuxbee::ui {

struct NavidromePage::Private {
    NavidromePage *page = nullptr;
    remote::KeyStore *keys = nullptr;
    remote::ServerList servers;
    QLineEdit *address = nullptr;
    QLineEdit *apiKey = nullptr;
    QPushButton *add = nullptr;
    QListWidget *list = nullptr;
    QPushButton *remove = nullptr;
    QLabel *status = nullptr;
    int checkTimeoutMs = 0;
    bool busy = false; // a check or a key store call is under way: Add stays off
    QPointer<remote::Check> check;

    Private(QSettings *settings, remote::KeyStore *keys)
        : keys(keys)
        , servers(settings, keys)
    {
    }

    static QString tr(const char *text) { return NavidromePage::tr(text); }
    void fill();
    void refresh(); // the buttons' enabled state
    void setBusy(bool on);
    void addClicked();
    void checked(
        const QUrl &url, const QString &key, bool keyRefused, bool ok, const QString &words);
    void keep(const QUrl &url, const QString &key, const QString &answered);
    void removeClicked();
};

void NavidromePage::Private::fill()
{
    list->clear();
    const QList<remote::ServerEntry> held = servers.servers();
    for (const remote::ServerEntry &entry : held) {
        auto *item = new QListWidgetItem(entry.address.toString(), list);
        item->setData(Qt::UserRole, entry.key);
    }
    refresh();
}

void NavidromePage::Private::refresh()
{
    add->setEnabled(!busy);
    remove->setEnabled(!busy && list->currentRow() >= 0);
}

void NavidromePage::Private::setBusy(bool on)
{
    busy = on;
    address->setEnabled(!on);
    apiKey->setEnabled(!on);
    refresh();
}

void NavidromePage::Private::addClicked()
{
    if (busy)
        return;
    const QUrl url(address->text().trimmed());
    const QString key = apiKey->text().trimmed();
    // An address that cannot be kept, no key, or a key store that cannot be used is the save's to
    // refuse, with its words: asking the server first would send a key that cannot be kept (and a
    // bad login is bound to fail; five failures lock it).
    if (!remote::httpAllowed(url) || key.isEmpty() || !keys->unavailableReason().isEmpty()) {
        const QString words = servers.add(url, key);
        status->setText(tr("%1 Nothing was kept.").arg(words));
        return;
    }
    setBusy(true);
    status->setText(tr("Asking Navidrome..."));
    // RM-PAGE: Add first checks the server.
    auto *run = new remote::Check(remote::Server { QStringLiteral("n0"), url, key }, page);
    if (checkTimeoutMs > 0)
        run->setTimeoutMs(checkTimeoutMs);
    check = run;
    QObject::connect(run, &remote::Check::finished, page,
        [this, run, url, key](bool ok, bool keyRefused, const QString &words) {
            run->deleteLater();
            checked(url, key, keyRefused, ok, words);
        });
    run->start();
}

void NavidromePage::Private::checked(
    const QUrl &url, const QString &key, bool keyRefused, bool ok, const QString &words)
{
    if (keyRefused) {
        // Nothing is kept, and the key stays in its field to be corrected.
        setBusy(false);
        status->setText(tr("Navidrome refused the key. Nothing was kept."));
        return;
    }
    keep(url, key, ok ? words : QString());
}

void NavidromePage::Private::keep(const QUrl &url, const QString &key, const QString &answered)
{
    // RM-SAVE. The key store may take a while (a locked wallet asks): Add stays off meanwhile.
    const QString refused = servers.add(url, key);
    setBusy(false);
    if (!refused.isEmpty()) {
        // Nothing was kept, and the key stays in its field, so that nothing typed is lost.
        status->setText(tr("%1 Nothing was kept.").arg(refused));
        return;
    }
    fill();
    apiKey->clear();
    if (answered.isEmpty())
        status->setText(tr("Kept. Navidrome did not answer; linuxBee will try again."));
    else
        status->setText(answered);
}

void NavidromePage::Private::removeClicked()
{
    if (busy)
        return;
    const QListWidgetItem *item = list->currentItem();
    if (!item)
        return;
    const QString serverKey = item->data(Qt::UserRole).toString();
    const QString shown = item->text();
    setBusy(true);
    const QString refused = servers.remove(serverKey);
    setBusy(false);
    if (!refused.isEmpty()) {
        status->setText(tr("%1 Nothing was removed.").arg(refused));
        return;
    }
    fill();
    status->setText(tr("Removed %1.").arg(shown));
}

NavidromePage::NavidromePage(QSettings *settings, remote::KeyStore *keys, QWidget *parent)
    : PreferencesPage(parent)
    , d(std::make_unique<Private>(settings, keys))
{
    d->page = this;

    d->address = new QLineEdit(this);
    d->address->setObjectName(QStringLiteral("address"));
    d->address->setPlaceholderText(tr("http://host:4533"));
    d->apiKey = new QLineEdit(this);
    d->apiKey->setObjectName(QStringLiteral("apiKey"));
    d->apiKey->setEchoMode(QLineEdit::Password); // RM-PAGE: the key is shown as dots
    d->add = new QPushButton(tr("Add"), this);
    d->add->setObjectName(QStringLiteral("add"));
    d->list = new QListWidget(this);
    d->list->setObjectName(QStringLiteral("servers"));
    d->remove = new QPushButton(tr("Remove"), this);
    d->remove->setObjectName(QStringLiteral("remove"));
    d->status = new QLabel(this);
    d->status->setObjectName(QStringLiteral("status"));
    d->status->setWordWrap(true);
    d->status->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *form = new QFormLayout;
    form->addRow(tr("Address"), d->address);
    form->addRow(tr("API key"), d->apiKey);
    auto *addRow = new QHBoxLayout;
    addRow->addStretch();
    addRow->addWidget(d->add);
    auto *removeRow = new QHBoxLayout;
    removeRow->addStretch();
    removeRow->addWidget(d->remove);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addLayout(addRow);
    layout->addWidget(new QLabel(tr("Servers"), this));
    layout->addWidget(d->list, 1);
    layout->addLayout(removeRow);
    layout->addWidget(d->status);

    connect(d->add, &QPushButton::clicked, this, [this] { d->addClicked(); });
    connect(d->remove, &QPushButton::clicked, this, [this] { d->removeClicked(); });
    connect(d->address, &QLineEdit::returnPressed, d->add, &QPushButton::click);
    connect(d->apiKey, &QLineEdit::returnPressed, d->add, &QPushButton::click);
    connect(d->list, &QListWidget::currentRowChanged, this, [this] { d->refresh(); });

    d->fill();
}

NavidromePage::~NavidromePage()
{
    // A check still under way ends with the page, before the part its answer would write to.
    delete d->check.data();
}

QString NavidromePage::title() const
{
    return tr("Navidrome");
}

void NavidromePage::load()
{
    d->fill();
}

QString NavidromePage::apply()
{
    // Nothing waits for apply: adding and removing took effect at once.
    return { };
}

bool NavidromePage::isModified() const
{
    return false;
}

void NavidromePage::setCheckTimeoutMs(int ms)
{
    d->checkTimeoutMs = ms;
}

}
