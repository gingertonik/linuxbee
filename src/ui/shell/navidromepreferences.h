#pragma once
class QSettings;

// Puts the Navidrome page into the preferences, after the pages installed before it.
// Contract: docs/spec/remote.md (RM-PAGE, RM-KEYS).
namespace linuxbee::ui {

class ToolsShell;

// Every page made is over these settings and the one system keyring store, which lives as long as
// the tools shell's page list does. The settings are not owned and must outlive every use of the
// preferences.
void installNavidromePreferences(ToolsShell *tools, QSettings *settings);

}
