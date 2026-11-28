#include "sdk_host/native_plugins.hpp"

#include <utility>

namespace roost::sdk_host {

NativePlugins::NativePlugins() = default;

NativePlugins::~NativePlugins() {
    // A handle must not go with a live init (NativeLibrary).
    while (!Plugins_.empty()) {
        Unload(Plugins_.begin()->first);
    }
}

std::expected<void, QString> NativePlugins::Load(const QString& pluginId,
                                                 const QString& directory,
                                                 const NativeSpec& spec) {
    Unload(pluginId);
    auto library = NativeLibrary::Open(pluginId, directory, spec);
    if (!library) {
        return std::unexpected(library.error());
    }
    auto host = std::make_unique<PluginHost>(pluginId);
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
    entry.Host->Close();
    entry.Library.Shutdown();
}

bool NativePlugins::IsLoaded(const QString& pluginId) const {
    return Plugins_.contains(pluginId);
}

}  // namespace roost::sdk_host
