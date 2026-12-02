#include "roost/status_items.hpp"

#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>

namespace roost {

StatusItems::StatusItems(QObject& window, PluginLoader& loader)
    : Window_(window), Loader_(loader) {
    connect(&Loader_, &PluginLoader::StatusItemsChanged, this,
            &StatusItems::Refresh);
    // Direct: after the signal the item is gone.
    connect(&Loader_, &PluginLoader::PanelAboutToBeDestroyed, this,
            &StatusItems::OnPanelAboutToBeDestroyed, Qt::DirectConnection);
    Refresh();
}

StatusItems::~StatusItems() {
    disconnect(&Loader_, nullptr, this, nullptr);
    QList<Entry> entries = std::move(Entries_);
    Entries_.clear();
    Write();
    for (const Entry& entry : entries) {
        Loader_.DestroyPanel(entry.Item.data());
    }
}

QStringList StatusItems::Ids() const {
    QStringList ids;
    for (const Entry& entry : Entries_) {
        ids.append(entry.Info.Plugin + u'/' + entry.Info.Id);
    }
    return ids;
}

void StatusItems::Refresh() {
    if (Refreshing_) {
        // CreateStatusItem disabled an item and emitted the signal; the outer
        // loop goes again.
        RefreshAgain_ = true;
        return;
    }
    Refreshing_ = true;
    do {
        RefreshAgain_ = false;
        // An item of a plugin that is gone or was loaded again is already
        // destroyed (OnPanelAboutToBeDestroyed); what is left is in order.
        QList<Entry> entries;
        for (const PluginLoader::StatusItemInfo& info : Loader_.StatusItems()) {
            const auto old =
                std::ranges::find_if(Entries_, [&](const Entry& e) {
                    return e.Info.Plugin == info.Plugin &&
                           e.Info.Id == info.Id && e.Item;
                });
            if (old != Entries_.end()) {
                entries.append(*old);
                continue;
            }
            if (QQuickItem* item =
                    Loader_.CreateStatusItem(info.Plugin, info.Id)) {
                entries.append({info, item});
            }
        }
        Entries_ = std::move(entries);
        Write();
    } while (RefreshAgain_);
    Refreshing_ = false;
}

void StatusItems::OnPanelAboutToBeDestroyed(QQuickItem* panel) {
    const auto found = std::ranges::find_if(
        Entries_, [&](const Entry& entry) { return entry.Item == panel; });
    if (found == Entries_.end()) {
        return;
    }
    // Out of the window's list first: it lets go of the item while it lives.
    Entries_.erase(found);
    Write();
}

void StatusItems::Write() {
    QVariantList list;
    for (const Entry& entry : Entries_) {
        if (!entry.Item) {
            continue;
        }
        list.append(
            QVariantMap{{QStringLiteral("pluginId"), entry.Info.Plugin},
                        {QStringLiteral("id"), entry.Info.Id},
                        {QStringLiteral("align"), entry.Info.Align},
                        {QStringLiteral("order"), entry.Info.Order},
                        {QStringLiteral("item"),
                         QVariant::fromValue<QQuickItem*>(entry.Item.data())}});
    }
    Window_.setProperty("statusItems", list);
}

}  // namespace roost
