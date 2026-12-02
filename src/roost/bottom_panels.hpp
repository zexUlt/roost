#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QStringList>

#include "qml_api/bottom_panel.hpp"
#include "roost/plugin_loader.hpp"

namespace roost {

// The controller of the bottom area (BottomPanelArea.qml, 06-panels.md): it
// answers `Roost.bottomPanel` (qml_api/bottom_panel.hpp), asks the loader for
// the instance of a panel that plugins contribute (`contributes.bottomPanels`),
// hands the current one to the window and takes it back when its plugin goes.
// Plain C++, made from main() next to Shell and StatusItems; GUI thread only.
//
// The window takes (written here): `bottomPanelCurrent`, null while the area is
// closed, else {pluginId, id, fullId, title, item}, `item` being the live
// instance (the area shows it, the loader owns it).
//
// An instance is made at the first open() of its panel and kept, closed or
// not, while its plugin lives (not at start: the area is hidden by default and
// a panel may be costly). If the root has a property `shown` it is set to true
// when the panel becomes the current one and to false when the area closes or
// another panel takes its place. An instance that cannot be made is a problem
// of the loader and open() does nothing.
//
// A plugin that goes (removed, disabled) or is loaded again (a changed
// manifest, Reload) destroys its instances: the area closes at once if one of
// them was current. A plugin that was loaded again and still declares the
// panel that was current gets it back: the controller opens it again when the
// loader says the set changed, with a new instance. A panel that was not
// current is made at its next open().
//
// It must be destroyed before the loader and the engine: its destructor gives
// the instances back to the loader.
class BottomPanels : public QObject {
    Q_OBJECT

public:
    // `window` is the window (the QML object), used and not owned; `api` is
    // the object QML sees as Roost.bottomPanel.
    BottomPanels(QObject& window, PluginLoader& loader, BottomPanel& api);
    ~BottomPanels() override;

    // The full ids of the panels that can be opened now, in the order of the
    // loader.
    QStringList Ids() const;

    // The full ids of the panels that have an instance now.
    QStringList Made() const;

private:
    struct Entry {
        QString FullId;
        QPointer<QQuickItem> Item;
    };

    bool Prepare(const QString& fullId);
    void OnCurrentChanged();
    void OnBottomPanelsChanged();
    void OnPanelAboutToBeDestroyed(QQuickItem* panel);
    QQuickItem* ItemOf(const QString& fullId) const;
    static void SetShown(QQuickItem* item, bool shown);
    void Write();

    QObject& Window_;
    PluginLoader& Loader_;
    BottomPanel& Api_;
    QList<Entry> Entries_;
    // The panel whose `shown` is true now.
    QString Shown_;
    // The panel that was current when its instance went with a plugin that is
    // loaded again; opened again at the next BottomPanelsChanged, if declared.
    QString Reopen_;
};

}  // namespace roost
