#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <expected>
#include <optional>
#include <utility>
#include <vector>

#include "core/key_chord.hpp"

namespace roost {

// The plugin API roostd serves (design.md §5). Version 0 is unstable: a
// plugin states the one it was written for and must match exactly.
inline const QString PLUGIN_API = QStringLiteral("0");

struct PluginCommand {
    QString Id;
    QString Title;
    // Why the command's `menu` (the menu of the macOS bar, design.md §5) is
    // not used; empty if it is, or is left out. The window puts the command
    // in Session then, and the registry reports it as a problem.
    QString MenuProblem;
    // `internal: true`: for calls from plugin code, not for a person: kept out
    // of the palette, the menu and the Keys page, and no key may run it.
    bool Internal = false;
};

// As declared: the registry parses the chords (design.md §16), so a broken one
// costs this keybinding and not the manifest. At least one of Key and Mac is
// set.
struct PluginKeybinding {
    QString Command;
    // Applies on every platform, and on macOS unless Mac is set.
    std::optional<QString> Key;
    // Replaces Key on macOS.
    std::optional<QString> Mac;
    // The panel type that must have focus; empty for any panel.
    QString When;
    // The command runs again on each auto-repeat of the held key.
    bool Repeat = false;
};

// An agent the plugin's backend serves (design.md §7).
struct PluginAgent {
    QString Id;
    // As declared, such as "nativeTuiAttach"; names roostd does not know
    // are kept.
    QStringList Capabilities;
};

// The "native" key: the QML module of the plugin and its library on the SDK
// (design.md §13, M9). roostd checks them; the window loads them.
struct PluginNative {
    // As declared, "6.N"; empty if the manifest leaves it out.
    QString Qt;
    // As declared, relative to the plugin directory; empty if left out.
    QString QmlImportPath;
    // As declared, relative to the plugin directory, without the extension;
    // empty if left out. Set together with Sdk.
    QString Library;
    // As declared, "MAJOR.MINOR" of the SDK the library was built with;
    // empty if left out.
    QString Sdk;
};

// plugin.json, checked. What the daemon acts on is parsed out; the rest of
// "contributes" (panels, settings) stays as JSON for the window.
struct PluginManifest {
    QString Id;
    QString Version;
    // What the user reads in a list: the manifest's "name", the id when it has
    // none or a name that does not fit (then NameProblem says why).
    QString Name;
    // Why the manifest's "name" is not used; empty if it is, or is left out.
    // The plugin loads all the same: the registry reports it as a problem.
    QString NameProblem;
    QString Directory;  // absolute; relative paths in the manifest start here
    // The backend's program and arguments; empty if the plugin has none. The
    // program is an absolute path inside Directory.
    QStringList Backend;
    QList<PluginCommand> Commands;
    QList<PluginKeybinding> Keybindings;
    QList<PluginAgent> Agents;
    // Absent when the manifest has no "native".
    std::optional<PluginNative> Native;
    QJsonObject Contributes;
    // `window.preload`: the window loads the plugin before roostd answers
    // plugins.list (design.md §5). Never with a Backend or a
    // Native->Library.
    bool Preload = false;
    // Found in the built-in path of roostd (BuiltInPluginsPath), never in the
    // user's plugin directory. Set by PluginHost::Load, not by ParseManifest;
    // plugins.list says it as `builtIn: true`.
    bool BuiltIn = false;
    // `experimental: true` in the manifest: the window marks the plugin in its
    // lists. plugins.list says it as `experimental: true`, absent otherwise.
    bool Experimental = false;
};

// Whether a library built with SDK declaredMajor.declaredMinor loads in a roost
// of SDK hostMajor.hostMinor: the same major; in 0.x the same minor too, as the
// ABI is not stable there, and from 1.0 a minor not newer (design
// design.md §5, "Версии SDK").
bool SdkVersionLoads(int hostMajor, int hostMinor, int declaredMajor,
                     int declaredMinor);

// Checks a manifest read from `directory`, which must be absolute. Unknown
// keys are ignored, so an older roostd reads a newer manifest of the same API.
// The backend program and the settings page are paths relative to the plugin
// directory that stay inside it, as written: symlinks are not followed.
// "native.qt" is a Qt of the major version roost is built with and a minor not
// newer than it, as Qt loads no newer one. "native.library" (a path inside the
// plugin directory, without the extension) and "native.sdk" come together, and
// the SDK is one that SdkVersionLoads accepts for the SDK of roost. A
// keybinding names a command of the same plugin. A plugin with agents has a
// backend to serve them. "window" is an object; its "preload" is a boolean, and
// true only in a plugin without a backend and without "native.library".
std::expected<PluginManifest, QString> ParseManifest(const QByteArray& json,
                                                     const QString& directory);

// The entry of the plugin in the answer of plugins.list: id, name, version,
// directory, contributes and, if the manifest declares it, native, and
// `builtIn: true` for a built-in plugin (absent otherwise). The window
// builds the entry of a plugin it preloads with the same function, so that the
// two compare equal when nothing changed.
QJsonObject PluginListEntry(const PluginManifest& plugin);

// Reads and checks <directory>/plugin.json.
std::expected<PluginManifest, QString> LoadManifest(const QString& directory);

// The directory with the built-in plugins of the package that roostd runs
// from, given the directory of the roostd binary: the first that exists of
// <dir>/../Resources/roost-plugins (.app), <dir>/../lib/roost/plugins
// (AppImage, FHS) and <dir>/../roost-plugins (build tree). Empty if none does.
QString BundledPluginsDirectory(const QString& applicationDirectory);

// The built-in plugins' directories, in load order: each absolute entry of
// ROOST_PLUGINS_PATH (separated by ':'), or `bundledDirectory` if the variable
// is unset, empty or has no absolute entry (an empty `bundledDirectory` adds
// nothing). Each directory is listed once, where it first comes. The window
// preloads from these, never from the user's directory.
QStringList BuiltInPluginsPath(const QString& bundledDirectory);

// Takes the user's plugin directory, <configDirectory>/plugins, out of `path`,
// the built-in directories (ROOST_PLUGINS_PATH may name it, and then it is in
// BuiltInPluginsPath): a plugin found there is the user's, never built-in.
// roostd does this before PluginHost::Load and the window before it preloads,
// so that they agree. Returns the directory (cleaned) if it was in `path`, an
// empty string if not.
QString RemoveUserPluginsDirectory(QStringList& path,
                                   const QString& configDirectory);

// Where plugins are looked for, in load order: BuiltInPluginsPath, then
// <config directory>/plugins. Each directory is listed once, where it first
// comes.
QStringList PluginSearchPath(const QString& configDirectory,
                             const QString& bundledDirectory);

// The subdirectories with a plugin.json, of each search directory in turn,
// by name within one, case first: "Zed" comes before "alpha". Missing search
// directories are skipped.
QStringList FindPluginDirectories(const QStringList& searchPath);

// A keybinding that counts, as the registry holds it for its platform.
struct KeyContribution {
    KeyChord Chord;
    // The panel type that must have focus; empty for any panel.
    QString When;
    QString Command;
    // The id of the plugin that owns the key.
    QString Plugin;
    // The command runs again on each auto-repeat of the held key.
    bool Repeat = false;
};

// The loaded plugins and who owns each contribution (design.md §5). The
// earlier plugin wins a conflict: a second plugin with a taken id is not
// loaded, and a command id, an agent id or a key that is taken stays with its
// first owner, and so do the keys bound to it. Every refusal is kept as a
// problem for the user to see. A key is the pair (parsed chord, `when`): the
// same chord in two panels is two keys, and Shift+Ctrl+N is Ctrl+Shift+N. A
// keybinding whose chord does not parse is a problem and does not act; the
// plugin and its other keybindings load.
//
// The pointers and the reference it hands out are good until the next Add.
class PluginRegistry {
public:
    // `platform` is the one whose chords count: a keybinding with only `mac`
    // does not act on Linux.
    explicit PluginRegistry(EPlatform platform = HostPlatform())
        : Platform_(platform) {}

    // False if the plugin is refused for its id.
    bool Add(PluginManifest manifest);

    // Notes a plugin that did not load at all, such as a broken manifest.
    void AddProblem(QString problem);

    // Notes an installed plugin that was left out because the settings disable
    // it (plugins.disabled), with its name. Once per id, in the order of the
    // calls; a second plugin with the id keeps the name of the first.
    void AddDisabled(const QString& pluginId, const QString& name,
                     bool experimental);

    // Null if there is no such plugin.
    const PluginManifest* Find(const QString& pluginId) const;

    // The plugin whose command this is, or null.
    const PluginManifest* CommandOwner(const QString& commandId) const;

    // The plugin that serves this agent, or null.
    const PluginManifest* AgentOwner(const QString& agentId) const;

    // The plugin whose binding of this chord, in the panel type `when` (empty
    // for any panel), counts, or null. A `key` that does not parse has no
    // owner.
    const PluginManifest* KeyOwner(const QString& key,
                                   const QString& when = {}) const;
    const PluginManifest* KeyOwner(const KeyChord& chord,
                                   const QString& when = {}) const;
    // Whether the plugin that owns the command says `internal: true` for it.
    bool IsInternalCommand(const QString& commandId) const;

    // In load order.
    const std::vector<PluginManifest>& Plugins() const { return Plugins_; }

    // The entry of a plugin of Plugins() in the answer of plugins.list: as
    // PluginListEntry, but `contributes.commands` lacks a command whose id an
    // earlier plugin has, and `contributes.keybindings` lacks a key whose
    // command the plugin does not own. These do not depend on the platform of
    // the window. A key ignored for the platform or for another plugin's key
    // stays: the window resolves it itself. Everything else in `contributes`
    // is as the manifest has it.
    QJsonObject ListEntry(const PluginManifest& plugin) const;

    const QStringList& Problems() const { return Problems_; }

    // The ids of the installed plugins left out by the settings, in load
    // order. Not a problem: the user asked for it.
    const QStringList& Disabled() const { return Disabled_; }

    // The ids of those of them whose manifest says `experimental: true`.
    const QStringList& DisabledExperimental() const {
        return DisabledExperimental_;
    }

    // The names of those plugins, by id.
    const QHash<QString, QString>& DisabledNames() const {
        return DisabledNames_;
    }

    // The keybindings that count, in load order, and the part of Problems()
    // that is about keybindings: the user sees these two as the contributions
    // of the keymap (design.md §16).
    const std::vector<KeyContribution>& KeyContributions() const {
        return KeyContributions_;
    }
    const QStringList& KeyProblems() const { return KeyProblems_; }

private:
    void KeyProblem(QString problem);

    // What of a plugin's commands and keybindings ListEntry keeps, by their
    // position in the manifest.
    struct Kept {
        QList<bool> Commands;
        QList<bool> Keybindings;
    };

    std::vector<PluginManifest> Plugins_;
    // In step with Plugins_.
    std::vector<Kept> Kept_;
    QHash<QString, std::size_t> ById_;
    QHash<QString, std::size_t> Commands_;
    // By KeyOf(chord, when).
    QHash<QString, std::size_t> Keys_;
    QHash<QString, std::size_t> Agents_;
    QStringList Problems_;
    QStringList Disabled_;
    QHash<QString, QString> DisabledNames_;
    QStringList DisabledExperimental_;
    std::vector<KeyContribution> KeyContributions_;
    QStringList KeyProblems_;
    EPlatform Platform_;
};

}  // namespace roost
