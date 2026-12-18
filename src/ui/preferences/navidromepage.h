#pragma once
#include <QSettings>

#include "preferences/preferencesdialog.h"
#include "remote/servers.h"

// Preferences > Navidrome: the servers linuxBee plays from. Contract: docs/spec/remote.md
// (RM-PAGE). Its widgets, by object name: "address" (a line edit), "apiKey" (a line edit, shown as
// dots), "add" (a button), "servers" (a list of the servers' addresses), "remove" (a button, for
// the one chosen), "status" (a label with the last words).
namespace linuxbee::ui {

class NavidromePage : public PreferencesPage {
    Q_OBJECT
public:
    NavidromePage(QSettings *settings, remote::KeyStore *keys, QWidget *parent = nullptr);
    ~NavidromePage() override;
    QString title() const override; // "Navidrome"
    void load() override;
    QString apply() override; // nothing waits for apply: adding and removing take effect at once
    bool isModified() const override;
    void setCheckTimeoutMs(int ms); // for tests

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}
