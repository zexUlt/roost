#pragma once

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <memory>
#include <optional>
#include <vector>

#include "api/plugin_service.hpp"
#include "qml_api/roost_singleton.hpp"
#include "sdk_host/native_plugins.hpp"

namespace roost {

// The window's loader of the QML panels of plugins (design.md §5): from the
// list roostd gives (PluginService) it makes, for each plugin, a QQmlContext
// and, for each panel type that the plugin contributes, a QQmlComponent, and
// it creates and destroys panel instances on request. Plain C++, not a QML
// type. GUI thread only.
//
// The loader validates `contributes.panels` itself: roostd checks only that
// it is an array. A broken panel disables only itself. The failure is logged
// (qWarning) and goes to Problems(); other panels of the plugin and other
// plugins load.
//
// On each Changed of PluginService the list is compared per plugin id on
// (directory, version, native, contributes): an unchanged plugin is not
// touched, its components and live panels stay; a removed plugin is unloaded;
// a changed one is unloaded and loaded again; a new one is loaded.
//
// Preload(dir) is the one load that does not come from roostd: before
// plugins.list answers, the window loads the built-in plugins whose manifest
// has `"window": {"preload": true}` (design.md §5), so that a plugin such as
// the log panel works while roostd is down. They are loaded as any plugin of a
// list is, and the first list is a diff against them: a plugin that the list
// has with the same directory, version, native and contributes stays, the same
// instance and the same components, with nothing reloaded; one the list lacks
// (the settings disable it) is unloaded; one with the same id from another
// directory is replaced. If roostd never answers they stay.
//
// A panel id in a manifest is a name relative to the plugin; the full id of
// the panel type is "<plugin id>.<name>".
//
// The manifest key `contributes.settings` names the QML file of the settings
// page of the plugin (design.md §5): a path, or an object {qml, title}. It is
// loaded like a panel, inside the plugin's directory, but it has no type id,
// inputs or outputs: a plugin has at most one page, and
// CreateSettingsPage(pluginId) makes an instance of it. A page that cannot be
// loaded is a problem with the panel name "(settings)"; a plugin without the
// key has no page and no problem.
//
// The manifest key `contributes.statusItems` lists the items of the status bar
// at the bottom of the window (design.md §6): `[{id, qml, align, order}]`.
// `id` is a name as a panel's (relative to the plugin, unique among its
// items), `qml` a path inside the plugin directory, `align` "left" or "right"
// (right when absent), `order` an integer (0 when absent). Each is loaded like
// a panel and made on request (CreateStatusItem); the root is an Item. An
// entry that does not hold, or does not compile, is a problem with the panel
// name "(status) <id>" ("(status)" without a usable id) and the others load.
// StatusItems() gives them in the order of the bar: left before right, then
// `order`, then the plugin id, then the item id.
//
// The manifest key `contributes.bottomPanels` lists the panels of the bottom
// area of the window (design.md §6): `[{id, qml, title}]`. `id` is a name as a
// panel's (relative to the plugin, unique among its bottom panels); the full id
// the API uses is "<plugin id>.<id>", as the full id of a panel type. `qml` is
// a path inside the plugin directory, `title` a non-empty string for the header
// of the area. Each is loaded like a panel and made on request
// (CreateBottomPanel); the root is an Item. An entry that does not hold, or
// does not compile, is a problem with the panel name "(bottom) <id>"
// ("(bottom)" without a usable id) and the others load. BottomPanels() gives
// them in the order of load of the plugins, then of the manifest.
//
// A plugin that declares `native.qmlImportPath` gets that directory on the
// import path of the engine, so its panels can import the QML module in it.
// The directories of the plugins go after every path the engine had, in load
// order: a plugin cannot shadow a module of roost (Roost.Api), and the earlier
// plugin keeps a module URI that two plugins ship. Qt loads the library of a
// module once and keeps it until exit: a changed library needs a new window.
//
// The loader owns the instances it creates (C++ ownership); the caller only
// shows the item (setParentItem) and gives it back with DestroyPanel. The
// caller must not delete a panel item itself, and must not call DestroyPanel
// from inside a JS call or an event handler of the panel being destroyed.
//
// When a diff loads a plugin after anything was unloaded in the life of the
// loader, the component cache of the engine is cleared once, so that edited
// QML is read from disk again. Qt clears only what nothing references: the
// components of the plugins that stay keep their cache entries.
//
// Reload(id) does for one plugin what the diff does for a changed one, from
// the data it was loaded with, and always clears the component cache: it is
// for the developer mode, where the files of the plugin changed on disk.
//
// A plugin with `native.library` gets its library first (design.md §5): the
// loader opens it through sdk_host::NativePlugins and calls init before any
// panel or settings page is made. A refusal (the library does not answer as the
// manifest says, or init fails) is a problem of the plugin with no panel name,
// and nothing of it is in the engine: no QML, no import path, no plugin
// directory. The libraries of a diff are opened before the import paths are
// set, the QML is loaded after. The library is closed last: Unload (a
// removed or changed plugin, Reload, the destructor) first destroys the
// instances and the context, then cancels the plugin's subscriptions and
// pending calls, then calls shutdown. The library itself stays in the process.
//
// It must be destroyed before the engine: its contexts and components belong
// to the engine, and deleting them after it is undefined. NativePlugins goes
// after it: the loader calls shutdown from its destructor.
class PluginLoader : public QObject {
    Q_OBJECT

public:
    // What a problem is about. Set where the problem is added: a panel id may
    // look like any of the names in parentheses below.
    enum class EKind {
        Panel,        // a panel; Panel is its id
        Native,       // the library of the plugin
        PanelList,    // the list of panels
        PanelEntry,   // a panel entry without a usable id
        Settings,     // the settings page
        Status,       // a status item, or the list of them
        Bottom,       // a bottom panel, or the list of them
        Declaration,  // a declared input or output of a panel: Panel is the
                      // panel's id, Declared names the declaration
    };

    // A panel that cannot be offered, or another part of a plugin that cannot
    // be used. Panel is the id of the panel, or a name in parentheses for what
    // has none: "(native)" for the library of the plugin, "(panels)" for the
    // list of panels, "(panel)" for a panel entry without a usable id,
    // "(settings)", "(status)" and "(bottom)", the last two with the item's id
    // after a space. The text shown comes from Kind, not from Panel.
    struct PanelProblem {
        QString Plugin;
        QString Panel;
        QString Message;
        EKind Kind = EKind::Panel;
        // For EKind::Declaration: the declaration, `input "x"`; else empty.
        QString Declared;

        // The text for the problem strip: "<what> is ignored: <Message>"
        // (docs/design/20-code.md, "Как сбой доходит до человека").
        QString Text() const;
    };

    // The name of a problem that is not a panel's: its kind and the name in
    // parentheses.
    struct ProblemName {
        EKind Kind;
        QString Panel;
    };

    // What a panel type declares: the plugin that has it and its typed inputs
    // and outputs, name -> type string ("SessionRef"), as the manifest has
    // them.
    struct PanelInfo {
        QString Plugin;
        QVariantMap Inputs;
        QVariantMap Outputs;
        // The panel says `companion: true` in its manifest.
        bool Companion = false;
        // The plugin says `experimental: true` in its manifest.
        bool Experimental = false;
        // The `title` of the panel in its manifest, "" if it has none.
        QString Title;
    };

    PluginLoader(QQmlEngine& engine, api::PluginService& plugins,
                 RoostSingleton& roost, sdk_host::NativePlugins& natives,
                 QObject* parent = nullptr);
    ~PluginLoader() override;

    // Loads the plugins that ask for it before roostd has answered: those of
    // BuiltInPluginsPath(bundledDirectory) (ROOST_PLUGINS_PATH, or the bundled
    // directory; never the user's plugin directory, even if the variable names
    // it) whose manifest has `window.preload`, in the order roostd would load
    // them, the first of an id winning. Does nothing once the list is there (it
    // is the truth) or something is loaded. A manifest that does not hold is
    // logged and left out (roostd reports it in its list too); a plugin that is
    // not preloaded is not touched. Emits the signals of a load. Call it before
    // the objects that read the loader are made, or after: both see the
    // plugins.
    void Preload(const QString& bundledDirectory);

    // The ids of the panel types that can be created, in load order of their
    // plugins, then in the order of the manifest.
    QStringList PanelTypes() const;

    // The declaration of a panel type that can be created (it is in
    // PanelTypes()), nullopt for any other.
    std::optional<PanelInfo> Info(const QString& panelId) const;

    const QList<PanelProblem>& Problems() const { return Problems_; }

    // A new instance of the panel type, or nullptr: the type is unknown or
    // disabled, or the creation failed (the root is not a QQuickItem, or the
    // component could not make it). A failure is a problem and disables the
    // type until its plugin is loaded again. The panel gets its own
    // QQmlContext, registered as the owner of its one-shot calls; if the root
    // has a property `pluginId` (also a `required` one), it is set to the id
    // of the plugin before Component.onCompleted, and a property `instanceId`
    // to `instanceId`, the id of the panel in the window's layout, the same
    // way. A plugin that is being
    // unloaded gives nothing: a slot of PanelAboutToBeDestroyed gets nullptr.
    // Each declared input and output must be a property of the root; a missing
    // one is a problem (the same one is not recorded twice), and the panel is
    // still created.
    QQuickItem* CreatePanel(const QString& panelId,
                            const QString& instanceId = QString());

    // The ids of the plugins that have a settings page that can be created,
    // in load order.
    QStringList SettingsPlugins() const;

    // A status item that can be created, as the manifest declares it.
    struct StatusItemInfo {
        QString Plugin;
        QString Id;
        // "left" or "right".
        QString Align;
        int Order = 0;
    };

    // The status items that can be created, in the order of the bar.
    std::vector<StatusItemInfo> StatusItems() const;

    // A new instance of the status item, or nullptr: the plugin or the item
    // is unknown, being unloaded or disabled, or the creation failed (the
    // root is not a QQuickItem, or the component could not make it). A
    // failure is a problem and disables the item until its plugin is loaded
    // again (StatusItemsChanged). Made as CreatePanel makes a panel: its own
    // QQmlContext, registered as the owner of its one-shot calls, the
    // properties `pluginId` and `instanceId` (empty) set before
    // Component.onCompleted when the root has them. It is torn down with
    // DestroyPanel, and with the plugin: PanelAboutToBeDestroyed is emitted
    // for it too.
    QQuickItem* CreateStatusItem(const QString& pluginId,
                                 const QString& itemId);

    // A bottom panel that can be created, as the manifest declares it.
    struct BottomPanelInfo {
        QString Plugin;
        QString Id;
        QString Title;
        // "<plugin id>.<id>": what Roost.bottomPanel takes.
        QString FullId() const { return Plugin + u'.' + Id; }
    };

    // The bottom panels that can be created, in load order of their plugins,
    // then in the order of the manifest.
    std::vector<BottomPanelInfo> BottomPanels() const;

    // A new instance of the bottom panel with the full id, or nullptr: the
    // panel is unknown, its plugin is being unloaded or it is disabled, or the
    // creation failed (the root is not a QQuickItem, or the component could not
    // make it). A failure is a problem and disables the panel until its plugin
    // is loaded again (BottomPanelsChanged). Made as CreatePanel makes a panel:
    // its own QQmlContext, registered as the owner of its one-shot calls, the
    // properties `pluginId` and `instanceId` (empty) set before
    // Component.onCompleted when the root has them. It is torn down with
    // DestroyPanel, and with the plugin: PanelAboutToBeDestroyed is emitted
    // for it too.
    QQuickItem* CreateBottomPanel(const QString& fullId);

    // A new instance of the settings page of the plugin, or nullptr: the
    // plugin is unknown, being unloaded or has no page, or the creation
    // failed (the root is not a QQuickItem, or the component could not make
    // it). A failure is a problem and disables the page until the plugin is
    // loaded again (SettingsPagesChanged). Made as CreatePanel makes a panel:
    // its own QQmlContext, registered as the owner of its one-shot calls, the
    // properties `pluginId` and `instanceId` (empty) set before
    // Component.onCompleted when the root has them. The page keeps its values
    // in the document of its plugin under the key `settings` (design.md §8).
    // It is torn down with DestroyPanel, and with the plugin: the signal
    // PanelAboutToBeDestroyed is emitted for it too.
    QQuickItem* CreateSettingsPage(const QString& pluginId);

    // Tears the instance down: PanelAboutToBeDestroyed (the item is alive, a
    // slot drops it and its bindings), then the owner of its calls, the item,
    // its context. Not through deleteLater. Does nothing for an item that is
    // not an instance of this loader. The caller must not call it from inside
    // a JS call or an event handler of the panel being destroyed (its frames
    // would run on a deleted object); a handler of the shell may.
    void DestroyPanel(QQuickItem* panel);

    // Unloads the plugin as the diff does for a changed one (its instances
    // with PanelAboutToBeDestroyed, the components, the context, its
    // problems), clears the component cache and loads it again from the same
    // declared data, in the same place of the load order. ProblemsChanged if
    // the problems were touched, PanelTypesChanged once. Nothing for an
    // unknown id. The caller must not call it from inside a JS call or an
    // event handler of a panel of the plugin: it destroys the panels (the
    // watcher calls it from a timer).
    void Reload(const QString& pluginId);

    // The id -> directory of the plugins that are loaded, as roostd gave them.
    QMap<QString, QString> PluginDirectories() const;

signals:
    // The set of loaded plugins changed: one was loaded, unloaded or loaded
    // again because its declaration changed (not by Reload). Once per list
    // that PluginService gave, after PanelTypesChanged, and also for a plugin
    // with no panel.
    void PluginsChanged();
    // The set of types that can be created changed, or a plugin was loaded
    // again (its instances are gone). Once per list that PluginService gave,
    // after all loads.
    void PanelTypesChanged();
    void ProblemsChanged();
    // The set of the plugins that have a settings page that can be created
    // changed, or a plugin was loaded again (its pages are gone). Once per
    // list that PluginService gave and once per Reload, after the other
    // signals; also when CreateSettingsPage disables a page.
    void SettingsPagesChanged();
    // The set of the status items that can be created changed, or a plugin was
    // loaded again (its items are gone). Once per list that PluginService gave
    // and once per Reload, after the other signals; also when CreateStatusItem
    // disables an item.
    void StatusItemsChanged();
    // The set of the bottom panels that can be created changed, or a plugin was
    // loaded again (its instances are gone). Once per list that PluginService
    // gave and once per Reload, after the other signals; also when
    // CreateBottomPanel disables a panel.
    void BottomPanelsChanged();
    // Before an instance is deleted, with the item alive. Also while a plugin
    // is unloaded. The slot must be direct: after the signal the item is gone.
    void PanelAboutToBeDestroyed(QQuickItem* panel);

private:
    struct PanelType {
        QString Id;
        QVariantMap Inputs;
        QVariantMap Outputs;
        bool Companion = false;
        QString Title;
        // Null when the component could not be made.
        std::unique_ptr<QQmlComponent> Component;
        // The creation failed once; until the plugin is loaded again.
        bool Disabled = false;
    };

    struct StatusType {
        QString Id;
        QString Align;
        int Order = 0;
        // Null when the component could not be made.
        std::unique_ptr<QQmlComponent> Component;
        // The creation failed once; until the plugin is loaded again.
        bool Disabled = false;
    };

    struct BottomType {
        QString Id;
        QString Title;
        // Null when the component could not be made.
        std::unique_ptr<QQmlComponent> Component;
        // The creation failed once; until the plugin is loaded again.
        bool Disabled = false;
    };

    struct Instance {
        QPointer<QQuickItem> Item;
        QPointer<QObject> Owner;
        QPointer<QQmlContext> Context;
    };

    struct Plugin {
        QString Id;
        QString Version;
        QString Directory;
        QJsonObject Native;
        QJsonObject Contributes;
        bool Experimental = false;
        // Loaded by Preload, from the window's own built-in directory, and not
        // replaced since. A list that calls the plugin built-in keeps it
        // whatever directory roostd says.
        bool Preloaded = false;
        std::unique_ptr<QQmlContext> Context;
        std::vector<PanelType> Panels;
        // The settings page: null when there is none or it could not be made.
        std::unique_ptr<QQmlComponent> Settings;
        // The creation of the page failed once; until the plugin is loaded
        // again.
        bool SettingsDisabled = false;
        std::vector<StatusType> StatusItems;
        std::vector<BottomType> BottomPanels;
        std::vector<Instance> Instances;
        // The ids this plugin has taken so far while loading.
        QSet<QString> Claimed;
        // Being torn down: CreatePanel skips the plugin.
        bool Unloading = false;
        // The library was refused: nothing of the plugin is in the engine.
        bool Refused = false;
    };

    struct Declared {
        QString Id;
        QString Version;
        QString Directory;
        QJsonObject Native;
        QJsonObject Contributes;
        // roostd says the plugin is built-in (`builtIn` in its entry).
        bool BuiltIn = false;
        // Made by Preload: the plugin that Open makes is a preloaded one.
        bool Preloaded = false;
        // `experimental: true` in its entry.
        bool Experimental = false;
    };

    void OnPluginsChanged();
    // Makes the loaded plugins the declared ones: the diff.
    void Apply(const std::vector<Declared>& declared);
    // One entry of plugins.list.
    static Declared DeclaredFrom(const QJsonObject& entry);
    std::vector<Declared> ReadDeclared() const;
    // Puts the import directories of the declared plugins after the engine's
    // own, in the order given, in place of the ones put before. Compared by
    // value (the canonical path, as the engine keeps it), never by position.
    // A directory that does not exist is left out; the next call tries again.
    void SetImportPaths(const std::vector<Declared>& declared);
    // The plugin with its context and, if it has a library, the library
    // opened and initialized; Refused if that failed (a problem is recorded).
    std::unique_ptr<Plugin> Open(const Declared& declared);
    // The QML of an opened plugin that was not refused: its directory, the
    // panels, the settings page.
    void LoadQml(Plugin& plugin);
    void LoadPanel(Plugin& plugin, const QJsonValue& entry);
    // Opens the native library of the plugin and calls its init, if the
    // manifest has one. The reason of a refusal, empty if there is none or it
    // loaded.
    QString LoadNative(const Plugin& plugin);
    void LoadSettings(Plugin& plugin);
    void LoadStatusItems(Plugin& plugin);
    void LoadStatusItem(Plugin& plugin, const QJsonValue& entry);
    void LoadBottomPanels(Plugin& plugin);
    void LoadBottomPanel(Plugin& plugin, const QJsonValue& entry);
    // Makes an instance of the component for the plugin and records it in
    // Instances; nullptr with the reason in `error`.
    // `what` names the kind in the message ("panel", "settings page").
    QQuickItem* Instantiate(Plugin& plugin, QQmlComponent& component,
                            const QString& instanceId, const QString& what,
                            QString& error);
    // Destroys the instances, the components, the context and the problems.
    // Marks the plugin Unloading first.
    void Unload(Plugin& plugin);
    void DestroyInstance(Instance& instance);
    // A panel's problem: panel is its id.
    void AddProblem(const QString& plugin, const QString& panel,
                    const QString& message);
    void AddProblem(const QString& plugin, const ProblemName& name,
                    const QString& message);
    // A declared input or output of a panel that the root lacks: declared is
    // `input "x"`, reason says why. The panel itself is created.
    void AddDeclarationProblem(const QString& plugin, const QString& panel,
                               const QString& declared, const QString& reason);
    void DropProblems(const QString& plugin);
    // The declared names that the root has no property for.
    void CheckDeclared(const Plugin& plugin, const PanelType& type,
                       const QQuickItem& item);

    QQmlEngine& Engine_;
    api::PluginService& Plugins_;
    RoostSingleton& Roost_;
    sdk_host::NativePlugins& Natives_;
    // In load order.
    std::vector<std::unique_ptr<Plugin>> Loaded_;
    QList<PanelProblem> Problems_;
    bool ProblemsDirty_ = false;
    // Something was unloaded earlier: a load clears the component cache.
    bool EverUnloaded_ = false;
    // The directories this loader put on the import path of the engine.
    QStringList ImportPaths_;
};

}  // namespace roost
