#include "shell/tagspreferences.h"

#include <QSettings>

#include "preferences/tagspage.h"
#include "shell/toolsshell.h"

namespace linuxbee::ui {

void installTagsPreferences(ToolsShell *tools, QSettings *settings)
{
    // W-ID3V1-PREF: each page made is over these settings; the saves read the setting themselves.
    tools->addPreferencesPage([settings]() -> PreferencesPage * { return new TagsPage(settings); });
}

}
