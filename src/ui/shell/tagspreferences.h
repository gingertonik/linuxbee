#pragma once
class QSettings;

// Puts the Tags page into the preferences, after the pages installed before it.
// Contract: docs/spec/tag-writing.md (W-ID3V1-PREF).
namespace linuxbee::ui {

class ToolsShell;

// Nothing is owned; both must outlive every use of the preferences.
void installTagsPreferences(ToolsShell *tools, QSettings *settings);

}
