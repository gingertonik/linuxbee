#include "preferences/tagspage.h"

// ID3V1-PREF stub: the builder replaces this file.
namespace linuxbee::ui {

struct TagsPage::Private { };

TagsPage::TagsPage(QSettings *, QWidget *parent)
    : PreferencesPage(parent)
    , d(new Private)
{
}

TagsPage::~TagsPage()
{
    delete d;
}

QString TagsPage::title() const
{
    return QString();
}

void TagsPage::load()
{
}

QString TagsPage::apply()
{
    return QString();
}

bool TagsPage::isModified() const
{
    return false;
}

}
