#pragma once

#include <QString>

#include <expected>
#include <map>
#include <memory>

#include "api/api.hpp"
#include "sdk_host/host.hpp"
#include "sdk_host/native_library.hpp"

namespace roost::sdk_host {

// The native libraries of the plugins that are loaded in this window, by
// plugin id (05-plugins.md, "Загрузка и рукопожатие"): for each, the
// NativeLibrary and the Host whose table it got in init. PluginLoader
// owns the order (the library before the QML of its plugin, shutdown after it);
// this class owns the pair and keeps the two calls that bracket the life of a
// plugin together. GUI thread only. It must outlive the PluginLoader that uses
// it, and goes with a Shutdown for each library still live. The Api of the
// window must outlive it: every Host is built over it.
class NativePlugins {
public:
    explicit NativePlugins(api::Api& api);
    ~NativePlugins();

    NativePlugins(const NativePlugins&) = delete;
    NativePlugins& operator=(const NativePlugins&) = delete;

    // Opens <directory>/<spec.Library>, checks it against the manifest
    // (NativeLibrary::Open) and calls its init with the table of a Host.
    // An id that is loaded already is refused (the loaded one stays): a second
    // Load without Unload is a bug of the caller. The error is a message for
    // the user, and nothing of the plugin stays loaded. A plugin whose qmldir
    // (next to the library) names a QML module URI that another plugin of this
    // process shipped is refused before its library is opened: Qt aborts the
    // process on a second registration of a module. The URI stays taken after
    // Unload, as Qt keeps the registration until exit.
    std::expected<void, QString> Load(const QString& pluginId,
                                      const QString& directory,
                                      const NativeSpec& spec);

    // The closing of a plugin: Host::Close cancels what it has pending (its
    // subscriptions and calls, the queued post_to_gui), then calls shutdown
    // with the table still valid. Nothing for an id that
    // has no live library. The library stays in the process.
    void Unload(const QString& pluginId);

    // Whether init of the library of this plugin is live.
    bool IsLoaded(const QString& pluginId) const;

private:
    struct Entry {
        // The table is valid until Shutdown has returned, so the host goes
        // after the library (members are destroyed in reverse order).
        std::unique_ptr<Host> Table;
        NativeLibrary Library;
    };

    api::Api& Api_;
    std::map<QString, Entry> Plugins_;
};

}  // namespace roost::sdk_host
