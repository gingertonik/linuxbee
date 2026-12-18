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
// nothing for apply(). The API key is read from its field, handed to the server list and to the
// check, and never put anywhere else: not into the status line, not into a log (RM-SECRET).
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
    void checked(const remote::ServerEntry &entry, bool ok, bool unreachable, const QString &words);
    void removeClicked();
};

void NavidromePage::Private::fill()
{
    list->clear();
    const QList<remote::ServerEntry> held = servers.servers();
    for (const remote::ServerEntry &entry : held) {
        // RM-STATE: a server whose key was never taken, or was refused, says so.
        QString text = entry.address.toString();
        if (entry.state == remote::ServerEntry::State::NotChecked)
            text += tr(" (not checked)");
        else if (entry.state == remote::ServerEntry::State::Refused)
            text += tr(" (key refused)");
        auto *item = new QListWidgetItem(text, list);
        item->setData(Qt::UserRole, entry.key);
        item->setData(Qt::UserRole + 1, entry.address.toString()); // the address alone, for words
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
    // RM-PAGE round 2: the server is kept first (RM-SAVE), and only then checked. Every refusal,
    // the key store's own write included, comes before the server hears the key. The key store may
    // take a while (a locked wallet asks): Add stays off meanwhile.
    setBusy(true);
    remote::ServerEntry entry;
    const QString refused = servers.add(url, key, &entry);
    if (!refused.isEmpty()) {
        // Nothing was kept, no request was made, and the key stays in its field.
        setBusy(false);
        status->setText(tr("%1 Nothing was kept.").arg(refused));
        return;
    }
    status->setText(tr("Asking Navidrome..."));
    auto *run = new remote::Check(remote::Server { entry.key, url, key }, page);
    if (checkTimeoutMs > 0)
        run->setTimeoutMs(checkTimeoutMs);
    check = run;
    QObject::connect(run, &remote::Check::finished, page,
        [this, run, entry](bool ok, bool, const QString &words) {
            const bool unreachable = run->unreachable();
            run->deleteLater();
            checked(entry, ok, unreachable, words);
        });
    run->start();
}

void NavidromePage::Private::checked(
    const remote::ServerEntry &entry, bool ok, bool unreachable, const QString &words)
{
    if (ok || unreachable) {
        // The server stays kept (it may be added away from home), and the key leaves its field.
        // RM-STATE: an answer marks it checked; no answer leaves it not checked.
        if (ok)
            servers.setState(entry.key, remote::ServerEntry::State::Checked);
        setBusy(false);
        fill();
        apiKey->clear();
        status->setText(
            ok ? words : tr("Kept. Navidrome did not answer; linuxBee will try again."));
        return;
    }
    // Anything else (a refused key, an HTTP answer, an answer it cannot read, an RM-ONLY refusal):
    // the server is taken back out, key and entry, and the key stays in its field.
    const QString notRemoved = servers.remove(entry.key);
    setBusy(false);
    fill();
    if (notRemoved.isEmpty())
        status->setText(tr("%1 Nothing was kept.").arg(words));
    else
        status->setText(tr("%1 The server could not be taken back out: %2").arg(words, notRemoved));
}

void NavidromePage::Private::removeClicked()
{
    if (busy)
        return;
    const QListWidgetItem *item = list->currentItem();
    if (!item)
        return;
    const QString serverKey = item->data(Qt::UserRole).toString();
    const QString shown = item->data(Qt::UserRole + 1).toString();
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
