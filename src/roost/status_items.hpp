#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QStringList>

#include "roost/plugin_loader.hpp"

namespace roost {

// The controller of the status bar (StatusBar.qml, design.md §6): it asks the
// loader for the status items that plugins contribute
// (`contributes.statusItems`), makes each, hands them to the window and takes
// them back when a plugin goes. Plain C++, made from main() next to Shell;
// GUI thread only. As SettingsPages is for the settings window.
//
// The window takes (written here): `statusItems`, a list of
// {pluginId, id, align, order, item} in the order of the bar (left before
// right, then `order`, then the plugin id, then the item id), `item` being the
// live item (the bar shows it, the loader owns it). The items are made at
// once, not on a first show: the bar is always in the window. An item that
// cannot be made is a problem of the loader and has no entry; a plugin that is
// loaded again gets new items.
//
// It must be destroyed before the loader and the engine: its destructor
// gives the items back to the loader.
class StatusItems : public QObject {
    Q_OBJECT

public:
    // `window` is the window (the QML object), used and not owned.
    StatusItems(QObject& window, PluginLoader& loader);
    ~StatusItems() override;

    // "<plugin id>/<item id>" of the items the window has now, in its order.
    QStringList Ids() const;

private:
    struct Entry {
        PluginLoader::StatusItemInfo Info;
        QPointer<QQuickItem> Item;
    };

    void Refresh();
    void OnPanelAboutToBeDestroyed(QQuickItem* panel);
    void Write();

    QObject& Window_;
    PluginLoader& Loader_;
    QList<Entry> Entries_;
    bool Refreshing_ = false;
    bool RefreshAgain_ = false;
};

}  // namespace roost
