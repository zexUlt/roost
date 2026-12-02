#include "roost/bottom_panels.hpp"

#include <QMetaObject>
#include <QVariant>
#include <QVariantMap>

#include <algorithm>

namespace roost {

BottomPanels::BottomPanels(QObject& window, PluginLoader& loader,
                           BottomPanel& api)
    : Window_(window), Loader_(loader), Api_(api) {
    connect(&Api_, &BottomPanel::currentChanged, this,
            &BottomPanels::OnCurrentChanged);
    connect(&Loader_, &PluginLoader::BottomPanelsChanged, this,
            &BottomPanels::OnBottomPanelsChanged);
    // Direct: after the signal the item is gone.
    connect(&Loader_, &PluginLoader::PanelAboutToBeDestroyed, this,
            &BottomPanels::OnPanelAboutToBeDestroyed, Qt::DirectConnection);
    Api_.SetPreparer([this](const QString& id) { return Prepare(id); });
    Write();
}

BottomPanels::~BottomPanels() {
    disconnect(&Loader_, nullptr, this, nullptr);
    disconnect(&Api_, nullptr, this, nullptr);
    Api_.SetPreparer({});
    Entries_.erase(std::remove_if(Entries_.begin(), Entries_.end(),
                                  [](const Entry& e) { return !e.Item; }),
                   Entries_.end());
    QList<Entry> entries = std::move(Entries_);
    Entries_.clear();
    Shown_.clear();
    Api_.Reset();
    Write();
    for (const Entry& entry : entries) {
        Loader_.DestroyPanel(entry.Item.data());
    }
}

QStringList BottomPanels::Ids() const {
    QStringList ids;
    for (const PluginLoader::BottomPanelInfo& info : Loader_.BottomPanels()) {
        ids.append(info.FullId());
    }
    return ids;
}

QStringList BottomPanels::Made() const {
    QStringList ids;
    for (const Entry& entry : Entries_) {
        if (entry.Item) {
            ids.append(entry.FullId);
        }
    }
    return ids;
}

QQuickItem* BottomPanels::ItemOf(const QString& fullId) const {
    const auto found = std::ranges::find_if(
        Entries_, [&](const Entry& e) { return e.FullId == fullId && e.Item; });
    return found != Entries_.end() ? found->Item.data() : nullptr;
}

bool BottomPanels::Prepare(const QString& fullId) {
    const std::vector<PluginLoader::BottomPanelInfo> known =
        Loader_.BottomPanels();
    if (std::ranges::none_of(
            known, [&](const auto& info) { return info.FullId() == fullId; })) {
        return false;
    }
    if (ItemOf(fullId) != nullptr) {
        return true;
    }
    QQuickItem* item = Loader_.CreateBottomPanel(fullId);
    if (item == nullptr) {
        return false;
    }
    Entries_.append({fullId, item});
    return true;
}

void BottomPanels::SetShown(QQuickItem* item, bool shown) {
    if (item != nullptr && item->metaObject()->indexOfProperty("shown") >= 0) {
        item->setProperty("shown", shown);
    }
}

void BottomPanels::OnCurrentChanged() {
    const QString now = Api_.current();
    // The panel that leaves is told before the area lets go of it.
    if (!Shown_.isEmpty() && Shown_ != now) {
        SetShown(ItemOf(Shown_), false);
        Shown_.clear();
    }
    QQuickItem* item = now.isEmpty() ? nullptr : ItemOf(now);
    if (!now.isEmpty() && item == nullptr) {
        // Not made by Prepare: nothing to show.
        Api_.Reset();
        return;
    }
    Write();
    if (item != nullptr) {
        Shown_ = now;
        SetShown(item, true);
    }
}

void BottomPanels::OnBottomPanelsChanged() {
    const QStringList known = Ids();
    if (!Api_.current().isEmpty() && !known.contains(Api_.current())) {
        Api_.Reset();
    }
    if (Reopen_.isEmpty()) {
        return;
    }
    const QString again = Reopen_;
    Reopen_.clear();
    if (known.contains(again) && Api_.current().isEmpty()) {
        Api_.open(again);
    }
}

void BottomPanels::OnPanelAboutToBeDestroyed(QQuickItem* panel) {
    const auto found = std::ranges::find_if(
        Entries_, [&](const Entry& entry) { return entry.Item == panel; });
    if (found == Entries_.end()) {
        return;
    }
    const QString id = found->FullId;
    // Out of the list first: the area lets go of the item while it lives.
    Entries_.erase(found);
    if (Shown_ == id) {
        Shown_.clear();
    }
    if (Api_.current() == id) {
        Reopen_ = id;
        Api_.Reset();
    }
}

void BottomPanels::Write() {
    QVariant value = QVariant::fromValue(nullptr);
    if (const QString id = Api_.current(); !id.isEmpty()) {
        if (QQuickItem* item = ItemOf(id)) {
            const auto known = Loader_.BottomPanels();
            const auto info = std::ranges::find_if(
                known, [&](const auto& i) { return i.FullId() == id; });
            if (info != known.end()) {
                value = QVariantMap{
                    {QStringLiteral("pluginId"), info->Plugin},
                    {QStringLiteral("id"), info->Id},
                    {QStringLiteral("fullId"), id},
                    {QStringLiteral("title"), info->Title},
                    {QStringLiteral("item"), QVariant::fromValue(item)}};
            }
        }
    }
    Window_.setProperty("bottomPanelCurrent", value);
}

}  // namespace roost
