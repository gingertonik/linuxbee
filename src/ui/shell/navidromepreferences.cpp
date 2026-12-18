#include "shell/navidromepreferences.h"

#include <QSettings>

#include <memory>

#include "preferences/keychainstore.h"
#include "preferences/navidromepage.h"
#include "shell/toolsshell.h"

namespace linuxbee::ui {

remote::KeyStore *installNavidromePreferences(ToolsShell *tools, QSettings *settings)
{
    // RM-KEYS: the window's keys are in the system keyring. The store is shared by every page made,
    // and kept alive by the factory that makes them.
    auto keys = std::make_shared<KeychainStore>();
    tools->addPreferencesPage([settings, keys]() -> PreferencesPage * {
        return new NavidromePage(settings, keys.get());
    });
    return keys.get();
}

}
