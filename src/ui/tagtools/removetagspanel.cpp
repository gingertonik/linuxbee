#include "tagtools/removetagspanel.h"

#include <QCheckBox>
#include <QFileInfo>
#include <QListWidget>
#include <QLocale>
#include <QListWidgetItem>
#include <QSettings>
#include <QVBoxLayout>

namespace linuxbee::ui {

struct RemoveTagsPanel::Private {
    QListWidget *fields = nullptr;
    QCheckBox *allTags = nullptr;
    QCheckBox *pictures = nullptr;
};

RemoveTagsPanel::RemoveTagsPanel(QWidget *parent)
    : ToolPanel(parent)
    , d(new Private)
{
    d->fields = new QListWidget(this);
    d->fields->setObjectName(QStringLiteral("fieldList"));
    // TT-REMOVE: the catalogue fields in catalogue order, without Rating; none ticked.
    QStringList names = tagFieldNames();
    names.removeAll(QStringLiteral("Rating"));
    for (const QString &name : names) {
        auto *item = new QListWidgetItem(name, d->fields);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }

    d->allTags = new QCheckBox(tr("All tags"), this);
    d->allTags->setObjectName(QStringLiteral("allTagsBox"));
    d->pictures = new QCheckBox(tr("Embedded pictures"), this);
    d->pictures->setObjectName(QStringLiteral("picturesBox"));

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(d->fields);
    layout->addWidget(d->allTags);
    layout->addWidget(d->pictures);

    auto changed = [this] { emit optionsChanged(); };
    connect(d->fields, &QListWidget::itemChanged, this, changed);
    connect(d->allTags, &QCheckBox::toggled, this, [this] {
        d->fields->setEnabled(!d->allTags->isChecked());
        emit optionsChanged();
    });
    connect(d->pictures, &QCheckBox::toggled, this, changed);
}

RemoveTagsPanel::~RemoveTagsPanel()
{
    delete d;
}

QString RemoveTagsPanel::title() const
{
    return tr("Remove Tags");
}

QString RemoveTagsPanel::problem() const
{
    const RemoveOptions o = options();
    if (o.fields.isEmpty() && !o.allTags && !o.removePictures)
        return tr("Choose what to remove");
    return QString();
}

QList<TagChanges> RemoveTagsPanel::changes(const QList<EditTarget> &targets) const
{
    if (!problem().isEmpty())
        return QList<TagChanges>(targets.size());
    const RemoveOptions o = options();
    QList<TagChanges> out;
    for (const EditTarget &target : targets)
        out.append(removeTags(target.tags, o));
    return out;
}

void RemoveTagsPanel::load(QSettings &)
{
    // TT-REMOVE: nothing is remembered, so that what was removed from one selection
    // is never ticked already for the next.
}

void RemoveTagsPanel::save(QSettings &) const
{
}

QString RemoveTagsPanel::warning(int tracks) const
{
    // TT-REMOVE, the warning: only "All tags" and "Embedded pictures" ask.
    const bool all = d->allTags->isChecked();
    const bool pictures = d->pictures->isChecked();
    if (!all && !pictures)
        return QString();
    const QString count = tracks == 1
        ? tr("1 file")
        : tr("%1 files").arg(QLocale(QLocale::English).toString(tracks));
    if (all && pictures)
        return tr("Remove every tag and the embedded pictures from %1? The rating and tags that "
                  "are not in the list go too. Undo brings them back, until the next tag "
                  "change or until the program closes.")
            .arg(count);
    if (all)
        return tr("Remove every tag from %1? The rating and tags that are not in the list go "
                  "too. Embedded pictures stay. Undo brings them back, until the next tag "
                  "change or until the program closes.")
            .arg(count);
    return tr("Remove the embedded pictures from %1? Undo brings them back, until the next tag "
              "change or until the program closes.")
        .arg(count);
}

QString RemoveTagsPanel::warning(int tracks, const QList<EditTarget> &targets) const
{
    const QString usual = warning(tracks);
    if (!d->allTags->isChecked())
        return usual;
    // TT-REMOVE, "what linuxBee does not show": only files asked to lose an APEv2 tag or an INFO
    // chunk are looked at, and at most five are named.
    const RemoveOptions o = options();
    QStringList items;
    qsizetype named = 0;
    for (const EditTarget &target : targets) {
        const TagChanges change = removeTags(target.tags, o);
        if (!change.apeTag.has_value() && !change.infoChunk.has_value())
            continue;
        const std::optional<HiddenWholeTag> hidden = hiddenWholeTag(target.path);
        if (!hidden)
            continue;
        ++named;
        if (items.size() < 5)
            items.append(QFileInfo(target.path).fileName() + QStringLiteral(", its ") + hidden->kind
                + QStringLiteral(" (") + hidden->keys.join(QStringLiteral(", "))
                + QLatin1Char(')'));
    }
    if (items.isEmpty())
        return usual;
    QString list = items.join(QStringLiteral("; "));
    if (named > 5) {
        const qsizetype more = named - 5;
        list += more == 1 ? tr("; and 1 more file")
                          : tr("; and %1 more files").arg(QLocale(QLocale::English).toString(more));
    }
    return tr("Remove all also deletes tags linuxBee does not show: %1.\n\n").arg(list) + usual;
}

RemoveOptions RemoveTagsPanel::options() const
{
    RemoveOptions o;
    for (int i = 0; i < d->fields->count(); ++i) {
        const QListWidgetItem *item = d->fields->item(i);
        if (item->checkState() == Qt::Checked)
            o.fields.append(item->text());
    }
    o.allTags = d->allTags->isChecked();
    o.removePictures = d->pictures->isChecked();
    return o;
}

}
