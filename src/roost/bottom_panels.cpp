#include "roost/bottom_panels.hpp"

#include <QJsonObject>
#include <QMetaObject>
#include <QVariant>
#include <QVariantMap>
#include <QtLogging>

#include <algorithm>
#include <utility>

namespace roost {

BottomPanels::BottomPanels(QObject& window, PluginLoader& loader,
                           BottomPanel& api, api::Api& store)
    : Window_(window), Loader_(loader), Api_(api), Store_(store) {
    connect(&Api_, &BottomPanel::currentChanged, this,
            &BottomPanels::OnCurrentChanged);
    connect(&Loader_, &PluginLoader::BottomPanelsChanged, this,
            &BottomPanels::OnBottomPanelsChanged);
    // Direct: after the signal the item is gone.
    connect(&Loader_, &PluginLoader::PanelAboutToBeDestroyed, this,
            &BottomPanels::OnPanelAboutToBeDestroyed, Qt::DirectConnection);
    Api_.SetPreparer([this](const QString& id) { return Prepare(id); });
    if (QQuickItem* area = Area()) {
        connect(area, SIGNAL(dragFinished()), this, SLOT(OnDragFinished()));
    }
    connect(&Store_, &api::Api::Connected, this, &BottomPanels::ReadState);
    connect(&Store_, &api::Api::Disconnected, this,
            &BottomPanels::OnDisconnected);
    // After the loader's own slot (it is made before this): the list is in.
    connect(&Store_.Plugins(), &api::PluginService::Changed, this,
            &BottomPanels::OnPluginsChanged);
    ListApplied_ = Store_.Plugins().IsLoaded();
    Write();
    ReadState();
}

BottomPanels::~BottomPanels() {
    disconnect(&Loader_, nullptr, this, nullptr);
    disconnect(&Api_, nullptr, this, nullptr);
    disconnect(&Store_, nullptr, this, nullptr);
    disconnect(&Store_.Plugins(), nullptr, this, nullptr);
    Api_.SetPreparer({});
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
        ResetQuietly();
        return;
    }
    Write();
    if (item != nullptr) {
        Shown_ = now;
        SetShown(item, true);
    }
    if (Quiet_ == 0) {
        // The user's choice, which the stored one does not outlive.
        Pending_.clear();
        Chosen_ = true;
        Persist();
    }
}

void BottomPanels::OnBottomPanelsChanged() {
    const QStringList known = Ids();
    if (!Api_.current().isEmpty() && !known.contains(Api_.current())) {
        ResetQuietly();
    }
    if (!Reopen_.isEmpty()) {
        const QString again = Reopen_;
        Reopen_.clear();
        if (known.contains(again) && Api_.current().isEmpty()) {
            OpenQuietly(again);
        }
    }
    TryRestore();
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
        ResetQuietly();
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

void BottomPanels::ResetQuietly() {
    ++Quiet_;
    Api_.Reset();
    --Quiet_;
}

void BottomPanels::OpenQuietly(const QString& fullId) {
    ++Quiet_;
    Api_.open(fullId);
    --Quiet_;
}

QQuickItem* BottomPanels::Area() const {
    return Window_.findChild<QQuickItem*>(QStringLiteral("bottomPanelArea"));
}

void BottomPanels::ReadState() {
    if (StateRequested_ || !Store_.IsConnected()) {
        return;
    }
    StateRequested_ = true;
    Store_.Store()
        .Get(QStringLiteral("layout"))
        .then(this, [this](rpc::Result answer) {
            if (!answer) {
                // Not written over: what is stored may be fine.
                // Not asked again until the next connection.
                qWarning(
                    "roost: the state of the bottom panel could not be read "
                    "(%s); it is read again at the next connection",
                    qPrintable(answer.error().Message));
                return;
            }
            const BottomPanelState state = ParseBottomPanel(
                answer->toObject().value(QStringLiteral("document")));
            for (const QString& line : state.Problems) {
                qWarning("roost: layout: %s", qPrintable(line));
            }
            StateWritable_ = state.Writable;
            if (state.Writable) {
                ApplyState(state);
            }
        });
}

void BottomPanels::ApplyState(const BottomPanelState& state) {
    // Applied once: the read after a reconnect only finds out whether the
    // document is writable, and what the user did while roostd was away is
    // written.
    if (std::exchange(Applied_, true)) {
        if (Chosen_) {
            Persist();
        }
        return;
    }
    QQuickItem* area = Area();
    const bool dragged =
        area != nullptr && area->property("draggedHeight").toDouble() >= 0;
    if (state.Height && area != nullptr && !dragged) {
        area->setProperty("draggedHeight", *state.Height);
    }
    // What the user did before the answer came (or while roostd was away) is
    // not undone by it: it is what is written now.
    if (Chosen_) {
        Persist();
        return;
    }
    if (state.Open) {
        Pending_ = state.Panel;
        TryRestore();
        // Waits for the first list only: a panel that the list does not have
        // is not opened by a plugin that is enabled hours later.
        if (ListApplied_) {
            Pending_.clear();
        }
    }
}

void BottomPanels::OnDisconnected() {
    // What was asked is lost with the connection, and what was read may be
    // stale: the state is read again when it is back, and not written until
    // then.
    StateRequested_ = false;
    StateWritable_ = false;
    ListApplied_ = false;
}

void BottomPanels::OnPluginsChanged() {
    ListApplied_ = true;
    TryRestore();
    Pending_.clear();
}

void BottomPanels::TryRestore() {
    if (Pending_.isEmpty()) {
        return;
    }
    if (!Api_.current().isEmpty()) {
        Pending_.clear();
        return;
    }
    if (Ids().contains(Pending_)) {
        const QString panel = std::exchange(Pending_, {});
        OpenQuietly(panel);
    }
}

void BottomPanels::Persist(bool heightOnly) {
    if (Quiet_ > 0 || !StateWritable_ || !Store_.IsConnected()) {
        return;
    }
    // Chosen_ stays until the store answers: a roostd that dies with this patch
    // in flight has not written it, and the write is made again at the next
    // connection.
    const quint64 serial = ++Sent_;
    const QString current = Api_.current();
    QJsonObject state;
    if (!heightOnly) {
        state.insert(QStringLiteral("open"), !current.isEmpty());
        // A closed area keeps the panel it had.
        if (!current.isEmpty()) {
            state.insert(QStringLiteral("panel"), current);
        }
    }
    // No height is none: null takes a stored one that was not usable away.
    QJsonValue height = QJsonValue::Null;
    if (const QQuickItem* area = Area()) {
        if (const double dragged = area->property("draggedHeight").toDouble();
            dragged >= 0) {
            height = dragged;
        }
    }
    state.insert(QStringLiteral("height"), height);
    Store_.Store()
        .Patch(QStringLiteral("layout"),
               QJsonObject{{QStringLiteral("bottomPanel"), state}})
        .then(this, [this, serial](rpc::Result answer) {
            if (!answer) {
                qWarning(
                    "roost: the state of the bottom panel was not saved: %s; "
                    "the document keeps the old state",
                    qPrintable(answer.error().Message));
                return;
            }
            // A newer patch has been sent since: its answer clears the choice.
            if (serial == Sent_) {
                Chosen_ = false;
            }
        });
}

void BottomPanels::OnDragFinished() {
    // A plugin that closed the area in the middle of the drag cancels it: that
    // is not the user's choice, and what the user dragged is not an open
    // area's.
    if (Api_.current().isEmpty() || Quiet_ > 0) {
        return;
    }
    Chosen_ = true;
    Persist(true);
}

}  // namespace roost
