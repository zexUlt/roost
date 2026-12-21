#include "roost/plugin_loader.hpp"

#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QMetaObject>
#include <QSet>
#include <QUrl>
#include <QtLogging>

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

#include "core/plugin_path.hpp"
#include "core/store.hpp"
#include "roostd/manifest.hpp"

namespace roost {

namespace {

// The path a manifest names, resolved, if it stays inside the plugin
// directory; empty if not (PathInsidePlugin, the rule roostd uses too).
QString InsidePlugin(const QString& directory, const QString& path) {
    return PathInsidePlugin(directory, path).value_or(QString());
}

// The names in a problem, where a panel has its id (PanelProblem).
constexpr QLatin1String STATUS_PROBLEM_PREFIX("(status)");
constexpr QLatin1String BOTTOM_PROBLEM_PREFIX("(bottom)");

PluginLoader::ProblemName NativeProblemName() {
    return {PluginLoader::EKind::Native, QStringLiteral("(native)")};
}

PluginLoader::ProblemName PanelListProblemName() {
    return {PluginLoader::EKind::PanelList, QStringLiteral("(panels)")};
}

PluginLoader::ProblemName PanelEntryProblemName() {
    return {PluginLoader::EKind::PanelEntry, QStringLiteral("(panel)")};
}

PluginLoader::ProblemName SettingsProblemName() {
    return {PluginLoader::EKind::Settings, QStringLiteral("(settings)")};
}

// The name of a status item in a problem: the id after the prefix, or the
// prefix alone.
PluginLoader::ProblemName StatusProblemName(const QString& id = QString()) {
    return {PluginLoader::EKind::Status,
            id.isEmpty() ? QString(STATUS_PROBLEM_PREFIX)
                         : QString(STATUS_PROBLEM_PREFIX) + u' ' + id};
}

// The name of a bottom panel in a problem: the id after the prefix, or the
// prefix alone.
PluginLoader::ProblemName BottomProblemName(const QString& id = QString()) {
    return {PluginLoader::EKind::Bottom,
            id.isEmpty() ? QString(BOTTOM_PROBLEM_PREFIX)
                         : QString(BOTTOM_PROBLEM_PREFIX) + u' ' + id};
}

// The id of an item in the name of a Status or Bottom problem, empty for the
// prefix alone.
QString ItemOf(const QString& name, QLatin1String prefix) {
    return name.size() > prefix.size() ? name.mid(prefix.size() + 1)
                                       : QString();
}

}  // namespace

QString PluginLoader::PanelProblem::Text() const {
    QString what;
    switch (Kind) {
        case EKind::Native:
            what = QStringLiteral("plugin %1").arg(Plugin);
            break;
        case EKind::PanelList:
            what = QStringLiteral("panel list of plugin %1").arg(Plugin);
            break;
        case EKind::PanelEntry:
            what = QStringLiteral("a panel of plugin %1").arg(Plugin);
            break;
        case EKind::Settings:
            what = QStringLiteral("settings page of plugin %1").arg(Plugin);
            break;
        case EKind::Status: {
            const QString item = ItemOf(Panel, STATUS_PROBLEM_PREFIX);
            what = item.isEmpty()
                       ? QStringLiteral("status items of plugin %1").arg(Plugin)
                       : QStringLiteral("status item %1 of plugin %2")
                             .arg(item, Plugin);
            break;
        }
        case EKind::Bottom: {
            const QString item = ItemOf(Panel, BOTTOM_PROBLEM_PREFIX);
            what =
                item.isEmpty()
                    ? QStringLiteral("bottom panels of plugin %1").arg(Plugin)
                    : QStringLiteral("bottom panel %1 of plugin %2")
                          .arg(item, Plugin);
            break;
        }
        case EKind::Panel:
            what = QStringLiteral("panel %1 of plugin %2").arg(Panel, Plugin);
            break;
        case EKind::Declaration:
            what = QStringLiteral("declared %1 of panel %2 of plugin %3")
                       .arg(Declared, Panel, Plugin);
            break;
    }
    return QStringLiteral("%1 is ignored: %2").arg(what, Message);
}

PluginLoader::PluginLoader(QQmlEngine& engine, api::PluginService& plugins,
                           RoostSingleton& roost,
                           sdk_host::NativePlugins& natives, QObject* parent)
    : QObject(parent),
      Engine_(engine),
      Plugins_(plugins),
      Roost_(roost),
      Natives_(natives) {
    connect(&Plugins_, &api::PluginService::Changed, this,
            &PluginLoader::OnPluginsChanged);
    if (Plugins_.IsLoaded()) {
        OnPluginsChanged();
    }
}

PluginLoader::~PluginLoader() {
    for (const auto& plugin : Loaded_) {
        plugin->Unloading = true;
    }
    for (const auto& plugin : Loaded_) {
        Unload(*plugin);
    }
}

QStringList PluginLoader::PanelTypes() const {
    QStringList types;
    for (const auto& plugin : Loaded_) {
        for (const PanelType& type : plugin->Panels) {
            if (!type.Disabled) {
                types.append(type.Id);
            }
        }
    }
    return types;
}

QStringList PluginLoader::SettingsPlugins() const {
    QStringList ids;
    for (const auto& plugin : Loaded_) {
        if (plugin->Settings && !plugin->SettingsDisabled &&
            !plugin->Unloading) {
            ids.append(plugin->Id);
        }
    }
    return ids;
}

std::vector<PluginLoader::StatusItemInfo> PluginLoader::StatusItems() const {
    std::vector<StatusItemInfo> items;
    for (const auto& plugin : Loaded_) {
        if (plugin->Unloading) {
            continue;
        }
        for (const StatusType& type : plugin->StatusItems) {
            if (!type.Disabled) {
                items.push_back({plugin->Id, type.Id, type.Align, type.Order});
            }
        }
    }
    std::ranges::sort(items,
                      [](const StatusItemInfo& a, const StatusItemInfo& b) {
                          // "left" sorts before "right".
                          return std::tie(a.Align, a.Order, a.Plugin, a.Id) <
                                 std::tie(b.Align, b.Order, b.Plugin, b.Id);
                      });
    return items;
}

std::vector<PluginLoader::BottomPanelInfo> PluginLoader::BottomPanels() const {
    std::vector<BottomPanelInfo> panels;
    for (const auto& plugin : Loaded_) {
        if (plugin->Unloading) {
            continue;
        }
        for (const BottomType& type : plugin->BottomPanels) {
            if (!type.Disabled) {
                panels.push_back({plugin->Id, type.Id, type.Title});
            }
        }
    }
    return panels;
}

std::optional<PluginLoader::PanelInfo> PluginLoader::Info(
    const QString& panelId) const {
    for (const auto& plugin : Loaded_) {
        for (const PanelType& type : plugin->Panels) {
            if (type.Id == panelId && !type.Disabled) {
                return PanelInfo{plugin->Id,           type.Inputs,
                                 type.Outputs,         type.Companion,
                                 plugin->Experimental, type.Title};
            }
        }
    }
    return std::nullopt;
}

PluginLoader::Declared PluginLoader::DeclaredFrom(const QJsonObject& entry) {
    return {entry.value("id").toString(),
            entry.value("version").toString(),
            entry.value("directory").toString(),
            entry.value("native").toObject(),
            entry.value("contributes").toObject(),
            entry.value("builtIn").toBool(),
            false,
            entry.value("experimental").toBool()};
}

void PluginLoader::Preload(const QString& bundledDirectory) {
    // roostd's answer is the truth, and a loaded plugin is not loaded twice.
    if (Plugins_.IsLoaded() || !Loaded_.empty()) {
        return;
    }
    QStringList path = BuiltInPluginsPath(bundledDirectory);
    // ROOST_PLUGINS_PATH may name the user's plugin directory (roostd searches
    // it then as a built-in one); the window never preloads from it.
    if (const auto config = ConfigDirectory()) {
        if (const QString user = RemoveUserPluginsDirectory(path, *config);
            !user.isEmpty()) {
            qWarning(
                "roost: preload: %s is the user's plugin directory; it is not "
                "preloaded from",
                qUtf8Printable(user));
        }
    }
    std::vector<Declared> declared;
    QSet<QString> seen;
    for (const QString& directory : FindPluginDirectories(path)) {
        const auto manifest = LoadManifest(directory);
        if (!manifest) {
            // roostd reports the same manifest in the problems of plugins.list
            // once it answers.
            qWarning("roost: preload: %s; the plugin is not preloaded",
                     qUtf8Printable(manifest.error()));
            continue;
        }
        // The first plugin with an id wins, as in roostd, preloaded or not.
        if (seen.contains(manifest->Id)) {
            continue;
        }
        seen.insert(manifest->Id);
        if (manifest->Preload) {
            Declared preloaded = DeclaredFrom(PluginListEntry(*manifest));
            preloaded.Preloaded = true;
            declared.push_back(std::move(preloaded));
        }
    }
    if (!declared.empty()) {
        Apply(declared);
    }
}

std::vector<PluginLoader::Declared> PluginLoader::ReadDeclared() const {
    std::vector<Declared> declared;
    QSet<QString> seen;
    const QJsonArray list = Plugins_.Plugins().value("plugins").toArray();
    for (const QJsonValue& entry : list) {
        const QJsonObject object = entry.toObject();
        const QString id = object.value("id").toString();
        if (id.isEmpty() || seen.contains(id)) {
            qWarning(
                "roost: plugins.list has an entry without a usable id; the "
                "entry is skipped");
            continue;
        }
        seen.insert(id);
        declared.push_back(DeclaredFrom(object));
    }
    return declared;
}

void PluginLoader::OnPluginsChanged() { Apply(ReadDeclared()); }

void PluginLoader::Apply(const std::vector<Declared>& listed) {
    const QStringList typesBefore = PanelTypes();
    bool reloaded = false;

    // A plugin that this window preloaded and roostd calls built-in is the
    // same plugin whatever directory roostd runs it from (an AppImage mounts
    // itself anew for every process): kept when version, native and contributes
    // match, as it was loaded from its own directory, which is what the rest
    // of the diff then reads. native and contributes hold paths as the manifest
    // writes them, relative to the plugin directory, so two copies compare
    // equal.
    std::vector<Declared> declared = listed;
    for (Declared& d : declared) {
        const auto old = std::ranges::find_if(
            Loaded_, [&](const auto& plugin) { return plugin->Id == d.Id; });
        if (old != Loaded_.end() && (*old)->Preloaded && d.BuiltIn &&
            d.Version == (*old)->Version && d.Native == (*old)->Native &&
            d.Contributes == (*old)->Contributes &&
            d.Experimental == (*old)->Experimental) {
            d.Directory = (*old)->Directory;
        }
    }

    // Mark what is gone or changed before tearing anything down: a slot of
    // PanelAboutToBeDestroyed may call CreatePanel.
    std::vector<Plugin*> doomed;
    for (const auto& plugin : Loaded_) {
        const auto same = std::ranges::find_if(
            declared, [&](const Declared& d) { return d.Id == plugin->Id; });
        if (same != declared.end() && same->Version == plugin->Version &&
            same->Directory == plugin->Directory &&
            same->Native == plugin->Native &&
            same->Contributes == plugin->Contributes &&
            same->Experimental == plugin->Experimental) {
            continue;
        }
        reloaded = reloaded || same != declared.end();
        plugin->Unloading = true;
        doomed.push_back(plugin.get());
    }
    // An unloaded plugin stays in Loaded_, empty, until the list is rebuilt.
    for (Plugin* plugin : doomed) {
        Unload(*plugin);
    }
    EverUnloaded_ = EverUnloaded_ || !doomed.empty();
    std::erase_if(Loaded_,
                  [](const auto& plugin) { return plugin->Unloading; });

    // Loaded_ holds only the plugins that stay, none moved from, while Load
    // runs. The new ones wait here until the list is put together.
    QSet<QString> kept;
    for (const auto& plugin : Loaded_) {
        kept.insert(plugin->Id);
    }
    // The libraries first: a refused plugin gives the engine nothing, not
    // even its import path.
    std::map<QString, std::unique_ptr<Plugin>> fresh;
    for (const Declared& d : declared) {
        if (kept.contains(d.Id)) {
            continue;
        }
        // Once per diff, so that edited QML is read from disk again.
        if (EverUnloaded_ && fresh.empty()) {
            Engine_.clearComponentCache();
        }
        fresh[d.Id] = Open(d);
    }
    // Before any QML: a panel is compiled with the import path it finds.
    std::vector<Declared> usable;
    for (const Declared& d : declared) {
        const auto old = std::ranges::find_if(
            Loaded_, [&](const auto& plugin) { return plugin->Id == d.Id; });
        const Plugin& plugin = old != Loaded_.end() ? **old : *fresh.at(d.Id);
        if (!plugin.Refused) {
            usable.push_back(d);
        }
    }
    SetImportPaths(usable);
    for (const Declared& d : declared) {
        if (const auto made = fresh.find(d.Id);
            made != fresh.end() && !made->second->Refused) {
            LoadQml(*made->second);
        }
    }

    std::vector<std::unique_ptr<Plugin>> ordered;
    for (const Declared& d : declared) {
        // Nothing runs from here on, so the moved-from entries are harmless.
        const auto old = std::ranges::find_if(Loaded_, [&](const auto& plugin) {
            return plugin && plugin->Id == d.Id;
        });
        ordered.push_back(old != Loaded_.end() ? std::move(*old)
                                               : std::move(fresh.at(d.Id)));
    }
    Loaded_ = std::move(ordered);

    if (ProblemsDirty_) {
        ProblemsDirty_ = false;
        emit ProblemsChanged();
    }
    if (reloaded || PanelTypes() != typesBefore) {
        emit PanelTypesChanged();
    }
    if (!doomed.empty() || !fresh.empty()) {
        emit PluginsChanged();
        emit SettingsPagesChanged();
        emit StatusItemsChanged();
        emit BottomPanelsChanged();
    }
}

void PluginLoader::Reload(const QString& pluginId) {
    const auto found = std::ranges::find_if(
        Loaded_, [&](const auto& plugin) { return plugin->Id == pluginId; });
    if (found == Loaded_.end() || (*found)->Unloading) {
        return;
    }
    Plugin& old = **found;
    const Declared declared{old.Id,        old.Version,     old.Directory,
                            old.Native,    old.Contributes, false,
                            old.Preloaded, old.Experimental};
    // A directory that was not there at the last diff may be now.
    // Unload leaves the plugin in Loaded_, empty: a slot of the signal that
    // calls CreatePanel gets nothing, and the place in the order stays.
    Unload(old);
    EverUnloaded_ = true;
    Engine_.clearComponentCache();
    // The library first, then the import paths without the refused.
    *found = Open(declared);
    Plugin& fresh = **found;
    std::vector<Declared> usable;
    for (const auto& plugin : Loaded_) {
        if (!plugin->Unloading && !plugin->Refused) {
            usable.push_back({plugin->Id,
                              plugin->Version,
                              plugin->Directory,
                              plugin->Native,
                              {}});
        }
    }
    SetImportPaths(usable);
    if (!fresh.Refused) {
        LoadQml(fresh);
    }

    if (ProblemsDirty_) {
        ProblemsDirty_ = false;
        emit ProblemsChanged();
    }
    emit PanelTypesChanged();
    emit SettingsPagesChanged();
    emit StatusItemsChanged();
    emit BottomPanelsChanged();
}

QMap<QString, QString> PluginLoader::PluginDirectories() const {
    QMap<QString, QString> directories;
    for (const auto& plugin : Loaded_) {
        if (!plugin->Unloading) {
            directories.insert(plugin->Id, plugin->Directory);
        }
    }
    return directories;
}

void PluginLoader::SetImportPaths(const std::vector<Declared>& declared) {
    // What the engine has, minus what this loader put there. By value, not by
    // position: the engine drops a directory that is gone and merges those
    // that are one after symlinks are resolved.
    QStringList paths = Engine_.importPathList();
    paths.removeIf(
        [&](const QString& path) { return ImportPaths_.contains(path); });
    QStringList added;
    for (const Declared& d : declared) {
        const QJsonValue value = d.Native.value("qmlImportPath");
        if (!value.isString()) {
            continue;
        }
        const QString path = InsidePlugin(d.Directory, value.toString());
        // roostd checks the path, so an empty one is not expected; the panels
        // of the plugin say what they miss. A directory that does not exist
        // has no canonical form: the engine would drop it, and it is tried
        // again at the next call.
        const QString canonical =
            path.isEmpty() ? QString() : QFileInfo(path).canonicalFilePath();
        if (canonical.isEmpty() || paths.contains(canonical) ||
            added.contains(canonical)) {
            continue;
        }
        added.append(canonical);
    }
    // Not addImportPath: it puts a path before the others, and a module of
    // roost must come first.
    Engine_.setImportPathList(paths + added);
    ImportPaths_ = added;
}

std::unique_ptr<PluginLoader::Plugin> PluginLoader::Open(
    const Declared& declared) {
    auto plugin = std::make_unique<Plugin>();
    plugin->Id = declared.Id;
    plugin->Version = declared.Version;
    plugin->Directory = declared.Directory;
    plugin->Native = declared.Native;
    plugin->Contributes = declared.Contributes;
    plugin->Preloaded = declared.Preloaded;
    plugin->Experimental = declared.Experimental;
    plugin->Context = std::make_unique<QQmlContext>(Engine_.rootContext());
    Plugin& ref = *plugin;
    // The library first: a plugin that is refused loads none of its QML.
    if (const QString refusal = LoadNative(ref); !refusal.isEmpty()) {
        AddProblem(ref.Id, NativeProblemName(), refusal);
        ref.Refused = true;
    }
    return plugin;
}

void PluginLoader::LoadQml(Plugin& plugin) {
    // The QML of the plugin that no panel made (a singleton of its module) is
    // its own by the file.
    Roost_.addPluginDirectory(plugin.Id, plugin.Directory);

    const QJsonValue panels = plugin.Contributes.value("panels");
    if (!panels.isUndefined() && !panels.isArray()) {
        AddProblem(plugin.Id, PanelListProblemName(),
                   QStringLiteral("\"panels\" must be an array"));
    }
    for (const QJsonValue& entry : panels.toArray()) {
        LoadPanel(plugin, entry);
    }
    LoadSettings(plugin);
    LoadStatusItems(plugin);
    LoadBottomPanels(plugin);
}

QString PluginLoader::LoadNative(const Plugin& plugin) {
    const QJsonValue library = plugin.Native.value("library");
    if (!library.isString()) {
        return {};
    }
    // roostd has checked the key: library and sdk come together, as strings.
    const sdk_host::NativeSpec spec{
        .Library = library.toString(),
        .Sdk = plugin.Native.value("sdk").toString(),
        .Qt = plugin.Native.value("qt").toString()};
    const auto loaded = Natives_.Load(plugin.Id, plugin.Directory, spec);
    if (loaded) {
        return {};
    }
    // The messages of sdk_host name the plugin; a problem names it already.
    QString reason = loaded.error();
    const QString named = QStringLiteral("plugin %1: ").arg(plugin.Id);
    if (reason.startsWith(named)) {
        reason.remove(0, named.size());
    }
    return reason.isEmpty() ? QStringLiteral("the library was refused")
                            : reason;
}

void PluginLoader::LoadSettings(Plugin& plugin) {
    const ProblemName name = SettingsProblemName();
    const QJsonValue declared = plugin.Contributes.value("settings");
    if (declared.isUndefined()) {
        return;
    }
    // The path alone, or {qml, title}: the title is the window's to read.
    const QJsonValue qml =
        declared.isObject() ? declared.toObject().value("qml") : declared;
    if (!qml.isString() || qml.toString().isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"settings\" must be a non-empty string"));
        return;
    }
    const QString path = InsidePlugin(plugin.Directory, qml.toString());
    if (path.isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"settings\" must be a path inside the "
                                  "plugin directory"));
        return;
    }
    if (!QFileInfo(path).isFile()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("file %1 does not exist").arg(path));
        return;
    }
    auto component = std::make_unique<QQmlComponent>(
        &Engine_, QUrl::fromLocalFile(path), QQmlComponent::PreferSynchronous);
    if (component->status() != QQmlComponent::Ready) {
        QString message = component->errorString().trimmed();
        if (message.isEmpty()) {
            message = QStringLiteral("the component is not ready");
        }
        AddProblem(plugin.Id, name, message);
        return;
    }
    plugin.Settings = std::move(component);
}

void PluginLoader::LoadStatusItems(Plugin& plugin) {
    const QJsonValue items = plugin.Contributes.value("statusItems");
    if (items.isUndefined()) {
        return;
    }
    if (!items.isArray()) {
        AddProblem(plugin.Id, StatusProblemName(),
                   QStringLiteral("\"statusItems\" must be an array"));
        return;
    }
    for (const QJsonValue& entry : items.toArray()) {
        LoadStatusItem(plugin, entry);
    }
}

void PluginLoader::LoadStatusItem(Plugin& plugin, const QJsonValue& entry) {
    if (!entry.isObject()) {
        AddProblem(plugin.Id, StatusProblemName(),
                   QStringLiteral("a status item entry must be an object"));
        return;
    }
    const QJsonObject item = entry.toObject();
    const QJsonValue idValue = item.value("id");
    if (!idValue.isString() || idValue.toString().isEmpty()) {
        AddProblem(plugin.Id, StatusProblemName(),
                   QStringLiteral("\"id\" must be a non-empty string"));
        return;
    }
    const QString id = idValue.toString();
    const ProblemName name = StatusProblemName(id);
    if (id.contains(u'.') || !Store::IsValidPluginId(id)) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("status item id must be a name of "
                                  "lowercase letters, digits, '_' and '-', "
                                  "without '.'"));
        return;
    }
    // Apart from the panel ids, which the set also holds.
    const QString claim = QStringLiteral("status:") + id;
    if (plugin.Claimed.contains(claim)) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("status item id is declared twice in the "
                                  "plugin"));
        return;
    }
    plugin.Claimed.insert(claim);
    const QJsonValue qml = item.value("qml");
    if (!qml.isString() || qml.toString().isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"qml\" must be a non-empty string"));
        return;
    }
    QString align = QStringLiteral("right");
    if (const QJsonValue value = item.value("align"); !value.isUndefined()) {
        if (!value.isString() || (value.toString() != QLatin1String("left") &&
                                  value.toString() != QLatin1String("right"))) {
            AddProblem(plugin.Id, name,
                       QStringLiteral("\"align\" must be \"left\" or "
                                      "\"right\""));
            return;
        }
        align = value.toString();
    }
    int order = 0;
    if (const QJsonValue value = item.value("order"); !value.isUndefined()) {
        const double number = value.toDouble();
        constexpr double limit = 1e9;
        if (!value.isDouble() || number != std::floor(number) ||
            std::abs(number) > limit) {
            AddProblem(plugin.Id, name,
                       QStringLiteral("\"order\" must be an integer between "
                                      "-1000000000 and 1000000000"));
            return;
        }
        order = static_cast<int>(number);
    }
    const QString path = InsidePlugin(plugin.Directory, qml.toString());
    if (path.isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"qml\" must be a path inside the plugin "
                                  "directory"));
        return;
    }
    if (!QFileInfo(path).isFile()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("file %1 does not exist").arg(path));
        return;
    }
    auto component = std::make_unique<QQmlComponent>(
        &Engine_, QUrl::fromLocalFile(path), QQmlComponent::PreferSynchronous);
    if (component->status() != QQmlComponent::Ready) {
        QString message = component->errorString().trimmed();
        if (message.isEmpty()) {
            message = QStringLiteral("the component is not ready");
        }
        AddProblem(plugin.Id, name, message);
        return;
    }
    StatusType type;
    type.Id = id;
    type.Align = align;
    type.Order = order;
    type.Component = std::move(component);
    plugin.StatusItems.push_back(std::move(type));
}

void PluginLoader::LoadBottomPanels(Plugin& plugin) {
    const QJsonValue panels = plugin.Contributes.value("bottomPanels");
    if (panels.isUndefined()) {
        return;
    }
    if (!panels.isArray()) {
        AddProblem(plugin.Id, BottomProblemName(),
                   QStringLiteral("\"bottomPanels\" must be an array"));
        return;
    }
    for (const QJsonValue& entry : panels.toArray()) {
        LoadBottomPanel(plugin, entry);
    }
}

void PluginLoader::LoadBottomPanel(Plugin& plugin, const QJsonValue& entry) {
    if (!entry.isObject()) {
        AddProblem(plugin.Id, BottomProblemName(),
                   QStringLiteral("a bottom panel entry must be an object"));
        return;
    }
    const QJsonObject panel = entry.toObject();
    const QJsonValue idValue = panel.value("id");
    if (!idValue.isString() || idValue.toString().isEmpty()) {
        AddProblem(plugin.Id, BottomProblemName(),
                   QStringLiteral("\"id\" must be a non-empty string"));
        return;
    }
    const QString id = idValue.toString();
    const ProblemName name = BottomProblemName(id);
    if (id.contains(u'.') || !Store::IsValidPluginId(id)) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("bottom panel id must be a name of "
                                  "lowercase letters, digits, '_' and '-', "
                                  "without '.'"));
        return;
    }
    // Apart from the panel ids and the status item ids, which the set also
    // holds.
    const QString claim = QStringLiteral("bottom:") + id;
    if (plugin.Claimed.contains(claim)) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("bottom panel id is declared twice in the "
                                  "plugin"));
        return;
    }
    plugin.Claimed.insert(claim);
    const QJsonValue qml = panel.value("qml");
    if (!qml.isString() || qml.toString().isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"qml\" must be a non-empty string"));
        return;
    }
    const QJsonValue title = panel.value("title");
    if (!title.isString() || title.toString().isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"title\" must be a non-empty string"));
        return;
    }
    const QString path = InsidePlugin(plugin.Directory, qml.toString());
    if (path.isEmpty()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("\"qml\" must be a path inside the plugin "
                                  "directory"));
        return;
    }
    if (!QFileInfo(path).isFile()) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("file %1 does not exist").arg(path));
        return;
    }
    auto component = std::make_unique<QQmlComponent>(
        &Engine_, QUrl::fromLocalFile(path), QQmlComponent::PreferSynchronous);
    if (component->status() != QQmlComponent::Ready) {
        QString message = component->errorString().trimmed();
        if (message.isEmpty()) {
            message = QStringLiteral("the component is not ready");
        }
        AddProblem(plugin.Id, name, message);
        return;
    }
    BottomType type;
    type.Id = id;
    type.Title = title.toString();
    type.Component = std::move(component);
    plugin.BottomPanels.push_back(std::move(type));
}

void PluginLoader::LoadPanel(Plugin& plugin, const QJsonValue& entry) {
    if (!entry.isObject()) {
        AddProblem(plugin.Id, PanelEntryProblemName(),
                   QStringLiteral("a panel entry must be an object"));
        return;
    }
    const QJsonObject panel = entry.toObject();
    const QJsonValue idValue = panel.value("id");
    if (!idValue.isString() || idValue.toString().isEmpty()) {
        AddProblem(plugin.Id, PanelEntryProblemName(),
                   QStringLiteral("\"id\" must be a non-empty string"));
        return;
    }
    const QString name = idValue.toString();
    if (name.contains(u'.') || !Store::IsValidPluginId(name)) {
        AddProblem(plugin.Id, name,
                   QStringLiteral("panel id must be a name of lowercase "
                                  "letters, digits, '_' and '-', without '.'"));
        return;
    }
    const QString id = plugin.Id + u'.' + name;
    if (plugin.Claimed.contains(id)) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("panel id is declared twice in the plugin"));
        return;
    }
    plugin.Claimed.insert(id);
    const QJsonValue qml = panel.value("qml");
    if (!qml.isString() || qml.toString().isEmpty()) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("\"qml\" must be a non-empty string"));
        return;
    }
    for (const char* key : {"inputs", "outputs"}) {
        const QJsonValue value = panel.value(QLatin1String(key));
        if (!value.isUndefined() && !value.isObject()) {
            AddProblem(plugin.Id, id,
                       QStringLiteral("\"%1\" must be an object").arg(key));
            return;
        }
    }
    if (const QJsonValue companion = panel.value("companion");
        !companion.isUndefined() && !companion.isBool()) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("\"companion\" must be a boolean"));
        return;
    }
    if (const QJsonValue title = panel.value("title");
        !title.isUndefined() &&
        (!title.isString() || title.toString().isEmpty())) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("\"title\" must be a non-empty string"));
        return;
    }
    const QString path = InsidePlugin(plugin.Directory, qml.toString());
    if (path.isEmpty()) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("\"qml\" must be a path inside the plugin "
                                  "directory"));
        return;
    }
    if (!QFileInfo(path).isFile()) {
        AddProblem(plugin.Id, id,
                   QStringLiteral("file %1 does not exist").arg(path));
        return;
    }
    auto component = std::make_unique<QQmlComponent>(
        &Engine_, QUrl::fromLocalFile(path), QQmlComponent::PreferSynchronous);
    if (component->status() != QQmlComponent::Ready) {
        QString message = component->errorString().trimmed();
        if (message.isEmpty()) {
            message = QStringLiteral("the component is not ready");
        }
        AddProblem(plugin.Id, id, message);
        return;
    }
    PanelType type;
    type.Id = id;
    type.Inputs = panel.value("inputs").toObject().toVariantMap();
    type.Outputs = panel.value("outputs").toObject().toVariantMap();
    type.Companion = panel.value("companion").toBool();
    type.Title = panel.value("title").toString();
    type.Component = std::move(component);
    plugin.Panels.push_back(std::move(type));
}

QQuickItem* PluginLoader::Instantiate(Plugin& plugin, QQmlComponent& component,
                                      const QString& instanceId,
                                      const QString& what, QString& error) {
    auto* context = new QQmlContext(plugin.Context.get());
    QObject* owner = Roost_.registerCallOwner(context, plugin.Id);
    QObject* object = component.beginCreate(context);
    if (object == nullptr) {
        error = component.errorString().trimmed();
        if (error.isEmpty()) {
            error = QStringLiteral("the %1 could not be created").arg(what);
        }
        delete context;
        return nullptr;
    }
    QJSEngine::setObjectOwnership(object, QJSEngine::CppOwnership);
    // Before the item registers anything: a window command that several
    // panels register runs in the one that has the focus.
    Roost_.bindCallOwnerPanel(owner, object);
    // Initial properties, so that `required` is satisfied.
    QVariantMap initial;
    if (object->metaObject()->indexOfProperty("pluginId") >= 0) {
        initial.insert(QStringLiteral("pluginId"), plugin.Id);
    }
    if (object->metaObject()->indexOfProperty("instanceId") >= 0) {
        initial.insert(QStringLiteral("instanceId"), instanceId);
    }
    if (!initial.isEmpty()) {
        component.setInitialProperties(object, initial);
    }
    component.completeCreate();
    auto* item = qobject_cast<QQuickItem*>(object);
    if (item == nullptr) {
        delete object;
        delete context;
        error = QStringLiteral("the root of the %1 must be an Item").arg(what);
        return nullptr;
    }
    plugin.Instances.push_back({item, owner, context});
    return item;
}

QQuickItem* PluginLoader::CreatePanel(const QString& panelId,
                                      const QString& instanceId) {
    for (const auto& plugin : Loaded_) {
        if (plugin->Unloading) {
            continue;
        }
        for (PanelType& type : plugin->Panels) {
            if (type.Id != panelId || type.Disabled) {
                continue;
            }
            const auto fail = [&](const QString& message) -> QQuickItem* {
                type.Disabled = true;
                AddProblem(plugin->Id, panelId, message);
                ProblemsDirty_ = false;
                emit ProblemsChanged();
                emit PanelTypesChanged();
                return nullptr;
            };
            QString error;
            QQuickItem* item = Instantiate(*plugin, *type.Component, instanceId,
                                           QStringLiteral("panel"), error);
            if (item == nullptr) {
                return fail(error);
            }
            CheckDeclared(*plugin, type, *item);
            return item;
        }
    }
    return nullptr;
}

QQuickItem* PluginLoader::CreateSettingsPage(const QString& pluginId) {
    for (const auto& plugin : Loaded_) {
        if (plugin->Id != pluginId) {
            continue;
        }
        if (plugin->Unloading || !plugin->Settings ||
            plugin->SettingsDisabled) {
            return nullptr;
        }
        QString error;
        QQuickItem* item = Instantiate(*plugin, *plugin->Settings, QString(),
                                       QStringLiteral("settings page"), error);
        if (item != nullptr) {
            return item;
        }
        plugin->SettingsDisabled = true;
        AddProblem(plugin->Id, SettingsProblemName(), error);
        ProblemsDirty_ = false;
        emit ProblemsChanged();
        emit SettingsPagesChanged();
        return nullptr;
    }
    return nullptr;
}

QQuickItem* PluginLoader::CreateStatusItem(const QString& pluginId,
                                           const QString& itemId) {
    for (const auto& plugin : Loaded_) {
        if (plugin->Id != pluginId) {
            continue;
        }
        if (plugin->Unloading) {
            return nullptr;
        }
        for (StatusType& type : plugin->StatusItems) {
            if (type.Id != itemId || type.Disabled) {
                continue;
            }
            QString error;
            QQuickItem* item =
                Instantiate(*plugin, *type.Component, QString(),
                            QStringLiteral("status item"), error);
            if (item != nullptr) {
                return item;
            }
            type.Disabled = true;
            AddProblem(plugin->Id, StatusProblemName(itemId), error);
            ProblemsDirty_ = false;
            emit ProblemsChanged();
            emit StatusItemsChanged();
            return nullptr;
        }
        return nullptr;
    }
    return nullptr;
}

QQuickItem* PluginLoader::CreateBottomPanel(const QString& fullId) {
    for (const auto& plugin : Loaded_) {
        if (plugin->Unloading || !fullId.startsWith(plugin->Id + u'.')) {
            continue;
        }
        // A plugin id may hold a dot (a and a.b): the name is what is left.
        const QString name = fullId.mid(plugin->Id.size() + 1);
        for (BottomType& type : plugin->BottomPanels) {
            if (type.Id != name || type.Disabled) {
                continue;
            }
            QString error;
            QQuickItem* item =
                Instantiate(*plugin, *type.Component, QString(),
                            QStringLiteral("bottom panel"), error);
            if (item != nullptr) {
                return item;
            }
            type.Disabled = true;
            AddProblem(plugin->Id, BottomProblemName(name), error);
            ProblemsDirty_ = false;
            emit ProblemsChanged();
            emit BottomPanelsChanged();
            return nullptr;
        }
    }
    return nullptr;
}

void PluginLoader::DestroyPanel(QQuickItem* panel) {
    if (panel == nullptr) {
        return;
    }
    for (const auto& plugin : Loaded_) {
        auto& instances = plugin->Instances;
        const auto found = std::ranges::find_if(
            instances, [&](const Instance& i) { return i.Item == panel; });
        if (found == instances.end()) {
            continue;
        }
        // Out of the list first: a slot of the signal may come back here.
        Instance instance = *found;
        instances.erase(found);
        DestroyInstance(instance);
        return;
    }
}

void PluginLoader::DestroyInstance(Instance& instance) {
    if (instance.Item) {
        emit PanelAboutToBeDestroyed(instance.Item);
    }
    // `unloading` is set while the owner is alive: a panel that closes what it
    // opened (chat.view) can still run its commands, which are matched to the
    // owner. The owner goes first, so by `Component.onDestruction` it is too
    // late. A panel with no such property is left as it is.
    if (instance.Item &&
        instance.Item->metaObject()->indexOfProperty("unloading") >= 0) {
        instance.Item->setProperty("unloading", true);
    }
    delete instance.Owner.data();
    delete instance.Item.data();
    delete instance.Context.data();
}

void PluginLoader::Unload(Plugin& plugin) {
    plugin.Unloading = true;
    // A slot of the signal may come back; CreatePanel skips the plugin, so the
    // loop ends, but nothing is left in Instances when the context goes.
    while (!plugin.Instances.empty()) {
        std::vector<Instance> instances = std::move(plugin.Instances);
        plugin.Instances.clear();
        for (Instance& instance : instances) {
            DestroyInstance(instance);
        }
    }
    plugin.Panels.clear();
    plugin.Settings.reset();
    plugin.StatusItems.clear();
    plugin.BottomPanels.clear();
    plugin.Context.reset();
    // Last: the instances and the context are gone, so nothing of the plugin's
    // QML calls it; then its subscriptions and calls, then shutdown.
    Natives_.Unload(plugin.Id);
    Roost_.dropPluginDirectory(plugin.Id);
    DropProblems(plugin.Id);
}

void PluginLoader::AddProblem(const QString& plugin, const QString& panel,
                              const QString& message) {
    AddProblem(plugin, ProblemName{EKind::Panel, panel}, message);
}

void PluginLoader::AddProblem(const QString& plugin, const ProblemName& name,
                              const QString& message) {
    // The developer log keeps its old form: "(no id)" where no panel id is
    // meant. Only the problem strip says more (PanelProblem::Text).
    const bool hasId = name.Kind != EKind::Native &&
                       name.Kind != EKind::PanelList &&
                       name.Kind != EKind::PanelEntry && !name.Panel.isEmpty();
    qWarning("roost: plugin %s, panel %s: %s; it is ignored",
             qPrintable(plugin),
             qPrintable(hasId ? name.Panel : QStringLiteral("(no id)")),
             qPrintable(message));
    Problems_.append({plugin, name.Panel, message, name.Kind, QString()});
    ProblemsDirty_ = true;
}

void PluginLoader::AddDeclarationProblem(const QString& plugin,
                                         const QString& panel,
                                         const QString& declared,
                                         const QString& reason) {
    qWarning(
        "roost: plugin %s, panel %s: declared %s: %s; the declaration is "
        "ignored",
        qPrintable(plugin), qPrintable(panel), qPrintable(declared),
        qPrintable(reason));
    Problems_.append({plugin, panel, reason, EKind::Declaration, declared});
    ProblemsDirty_ = true;
}

void PluginLoader::CheckDeclared(const Plugin& plugin, const PanelType& type,
                                 const QQuickItem& item) {
    bool added = false;
    const auto check = [&](const QVariantMap& declared, const char* kind) {
        for (auto it = declared.begin(); it != declared.end(); ++it) {
            if (item.metaObject()->indexOfProperty(qPrintable(it.key())) >= 0) {
                continue;
            }
            const QString name =
                QStringLiteral("%1 \"%2\"").arg(QLatin1String(kind), it.key());
            const bool known = std::ranges::any_of(
                Problems_, [&](const PanelProblem& problem) {
                    return problem.Plugin == plugin.Id &&
                           problem.Panel == type.Id &&
                           problem.Kind == EKind::Declaration &&
                           problem.Declared == name;
                });
            if (!known) {
                AddDeclarationProblem(
                    plugin.Id, type.Id, name,
                    QStringLiteral("it is not a property of the root"));
                added = true;
            }
        }
    };
    check(type.Inputs, "input");
    check(type.Outputs, "output");
    if (added) {
        ProblemsDirty_ = false;
        emit ProblemsChanged();
    }
}

void PluginLoader::DropProblems(const QString& plugin) {
    const qsizetype before = Problems_.size();
    Problems_.removeIf(
        [&](const PanelProblem& problem) { return problem.Plugin == plugin; });
    if (Problems_.size() != before) {
        ProblemsDirty_ = true;
    }
}

}  // namespace roost
