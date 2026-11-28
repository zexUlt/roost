#include "sdk_host/native_plugins.hpp"

#include <QtLogging>

#include <utility>

namespace roost::sdk_host {

NativePlugins::NativePlugins(api::Api& api) : Api_(api) {}

NativePlugins::~NativePlugins() {
    // A handle must not go with a live init (NativeLibrary).
    while (!Plugins_.empty()) {
        Unload(Plugins_.begin()->first);
    }
}

std::expected<void, QString> NativePlugins::Load(const QString& pluginId,
                                                 const QString& directory,
                                                 const NativeSpec& spec) {
    // A second Load without Unload is a bug of the caller: the plugin may
    // have live QML, and shutting it down here would pull the library from
    // under it.
    if (Plugins_.contains(pluginId)) {
        qWarning("roost: plugin %s is loaded already", qPrintable(pluginId));
        return std::unexpected(
            QStringLiteral("plugin %1: already loaded").arg(pluginId));
    }
    auto library = NativeLibrary::Open(pluginId, directory, spec);
    if (!library) {
        return std::unexpected(library.error());
    }
    auto host = std::make_unique<Host>(Api_, pluginId);
    if (auto initialized = library->Init(host->Table()); !initialized) {
        return std::unexpected(initialized.error());
    }
    Plugins_.emplace(pluginId,
                     Entry{std::move(host), std::move(library.value())});
    return {};
}

void NativePlugins::Unload(const QString& pluginId) {
    const auto found = Plugins_.find(pluginId);
    if (found == Plugins_.end()) {
        return;
    }
    // Out of the map first: the table must stay valid while shutdown runs, and
    // a call back into this class from the plugin finds nothing.
    Entry entry = std::move(found->second);
    Plugins_.erase(found);
    entry.Table->Close();
    entry.Library.Shutdown();
}

bool NativePlugins::IsLoaded(const QString& pluginId) const {
    return Plugins_.contains(pluginId);
}

}  // namespace roost::sdk_host
