#include "preferences/tagspage.h"

#include <QCheckBox>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace linuxbee::ui {

namespace {

// W-ID3V1-PREF: checked unless tags/writeId3v1 holds false or 0, in any case of letters; missing
// is checked.
bool storedWriteId3v1(const QSettings *settings)
{
    const QString text = settings->value(QStringLiteral("tags/writeId3v1")).toString().toLower();
    return !(text == QStringLiteral("false") || text == QStringLiteral("0"));
}

}

struct TagsPage::Private {
    QSettings *settings = nullptr;
    TagsPage *owner = nullptr;
    QCheckBox *writeId3v1Box = nullptr;

    // What load() showed: the baseline "modified" is measured against.
    bool shownWriteId3v1 = true;
    // The last answer of isModified() that modifiedChanged announced.
    bool announced = false;

    // Announce a change of the answer, and only a change.
    void noticeChange()
    {
        const bool now = owner->isModified();
        if (now != announced) {
            announced = now;
            emit owner->modifiedChanged();
        }
    }
};

TagsPage::TagsPage(QSettings *settings, QWidget *parent)
    : PreferencesPage(parent)
    , d(new Private)
{
    d->settings = settings;
    d->owner = this;

    auto *layout = new QVBoxLayout(this);
    d->writeId3v1Box = new QCheckBox(tr("Also save ID3v1 tags (MP3)"), this);
    d->writeId3v1Box->setObjectName(QStringLiteral("writeId3v1Box"));
    layout->addWidget(d->writeId3v1Box);
    layout->addStretch();

    connect(d->writeId3v1Box, &QCheckBox::toggled, this, [this](bool) { d->noticeChange(); });

    load();
}

TagsPage::~TagsPage()
{
    delete d;
}

QString TagsPage::title() const
{
    return tr("Tags");
}

void TagsPage::load()
{
    // The box is filled without announcing the step; one answer follows.
    {
        QSignalBlocker blocker(d->writeId3v1Box);
        d->shownWriteId3v1 = storedWriteId3v1(d->settings);
        d->writeId3v1Box->setChecked(d->shownWriteId3v1);
    }
    d->noticeChange();
}

QString TagsPage::apply()
{
    // Never refuses; nothing to store means nothing happens.
    if (!isModified())
        return { };
    const bool checked = d->writeId3v1Box->isChecked();
    d->settings->setValue(QStringLiteral("tags/writeId3v1"), checked);
    d->shownWriteId3v1 = checked;
    d->noticeChange();
    return { };
}

bool TagsPage::isModified() const
{
    return d->writeId3v1Box->isChecked() != d->shownWriteId3v1;
}

}
