#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QStringList>

#include "api/api.hpp"
#include "qml_api/bottom_panel.hpp"
#include "roost/layout_model.hpp"
#include "roost/plugin_loader.hpp"

namespace roost {

// The controller of the bottom area (BottomPanelArea.qml, design.md §6): it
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
// The state is kept in the `layout` document under the optional key
// `bottomPanel: {open, panel, height}` (design.md §8, layout_model.hpp),
// outside the layout and its undo, as `listsHidden` is kept. It is read when
// the connection is up (`Api::Connected`, the controller is made before that):
// the state applies once per session, the height the user dragged to goes to
// the area, and the area opens on `panel` as soon as the loader has that panel;
// the panel waits for the first list of plugins only, and one that is not in it
// is forgotten (the stored state is left as it is, until the user opens a
// panel). A read that failed with the connection is asked again at the next
// one; what the user did before the read, while roostd was away, or in a patch
// that roostd did not answer, is written after it instead of the stored state
// being applied. It is written by its own `store.patch` when the user opens,
// closes or switches the panel and, with the height only, when a drag of the
// divider ends while the area is open
// (`dragFinished` of the area), not before the document is read and not without
// a connection. What the plugins do (a plugin that goes or is loaded again
// closes the area, and opens it again) is not the user's choice and is not
// written.
//
// It must be destroyed before the loader and the engine: its destructor gives
// the instances back to the loader.
class BottomPanels : public QObject {
    Q_OBJECT

public:
    // `window` is the window (the QML object), used and not owned; `api` is
    // the object QML sees as Roost.bottomPanel; `store` is where the state is
    // kept.
    BottomPanels(QObject& window, PluginLoader& loader, BottomPanel& api,
                 api::Api& store);
    ~BottomPanels() override;

    // The full ids of the panels that can be opened now, in the order of the
    // loader.
    QStringList Ids() const;

    // The full ids of the panels that have an instance now.
    QStringList Made() const;

private slots:
    // The area's `dragFinished()`, connected by name: the signal is a QML one.
    void OnDragFinished();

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
    // Reads the stored state once the connection is up.
    void ReadState();
    void ApplyState(const BottomPanelState& state);
    // The connection is lost: the state is read again when it is back.
    void OnDisconnected();
    // The list of plugins is applied (by the loader first).
    void OnPluginsChanged();
    // Opens the stored panel if it is there now and the user has not chosen.
    void TryRestore();
    // Writes the state as it is now, if it is known where it goes; only the
    // height (the end of a drag) or all of it.
    void Persist(bool heightOnly = false);
    // The area of the window, or null in a window that has none.
    QQuickItem* Area() const;
    // What the plugins do, not written: the call with the state not saved.
    void ResetQuietly();
    void OpenQuietly(const QString& fullId);

    QObject& Window_;
    PluginLoader& Loader_;
    BottomPanel& Api_;
    api::Api& Store_;
    QList<Entry> Entries_;
    // The panel whose `shown` is true now.
    QString Shown_;
    // The panel that was current when its instance went with a plugin that is
    // loaded again; opened again at the next BottomPanelsChanged, if declared.
    QString Reopen_;
    // The stored state was asked for; answered and usable (the document may
    // be written); the panel it names, to be opened when the loader has it.
    bool StateRequested_ = false;
    bool StateWritable_ = false;
    QString Pending_;
    // The user chose (opened, closed, switched, dragged) and the store has not
    // answered that it is written: before the read, while roostd was away, or
    // while the patch is in flight (roostd may die with it). The next read
    // keeps it and writes it instead of applying the stored one.
    bool Chosen_ = false;
    // The patches sent so far: an answer clears Chosen_ only if no later patch
    // has been sent.
    quint64 Sent_ = 0;
    // The stored state was applied (once per session, not at a reconnect).
    bool Applied_ = false;
    // The first list of plugins of this connection is applied.
    bool ListApplied_ = false;
    // Above zero while a change of `current` is the plugins' or the restore's.
    int Quiet_ = 0;
};

}  // namespace roost
