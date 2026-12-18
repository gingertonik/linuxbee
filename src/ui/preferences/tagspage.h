#pragma once
#include "preferences/preferencesdialog.h"

class QSettings;

// The Tags page of the preferences: whether a save of an MP3 also keeps an ID3v1 tag (W-ID3V1).
// Contract: docs/spec/tag-writing.md (W-ID3V1-PREF). The page only edits the setting
// `tags/writeId3v1` (absent: on); the tools shell reads it at each save.
namespace linuxbee::ui {

class TagsPage : public PreferencesPage {
    Q_OBJECT
public:
    // The settings are not owned and must outlive the page. Its one check box is `writeId3v1Box`.
    explicit TagsPage(QSettings *settings, QWidget *parent = nullptr);
    ~TagsPage() override;

    QString title() const override; // "Tags"
    void load() override;
    QString apply() override;
    bool isModified() const override;

private:
    struct Private;
    Private *d;
};

}
