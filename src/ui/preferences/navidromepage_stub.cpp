#include "preferences/navidromepage.h"

// N-2 stub: the builder replaces this file (RM-PAGE).
namespace linuxbee::ui {

struct NavidromePage::Private { };

NavidromePage::NavidromePage(QSettings *, remote::KeyStore *, QWidget *parent)
    : PreferencesPage(parent)
    , d(std::make_unique<Private>())
{
}

NavidromePage::~NavidromePage() = default;

QString NavidromePage::title() const
{
    return QStringLiteral("Navidrome");
}

void NavidromePage::load()
{
}

QString NavidromePage::apply()
{
    return { };
}

bool NavidromePage::isModified() const
{
    return false;
}

void NavidromePage::setCheckTimeoutMs(int)
{
}

}
