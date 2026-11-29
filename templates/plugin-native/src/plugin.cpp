// The library of the plugin: roost opens it before any QML of the plugin and
// calls init with the host. ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION come
// from roost_add_plugin (CMakeLists.txt).
#include <roost/plugin.hpp>

namespace {

// Made in init, deleted in shutdown. Start threads in the constructor only if
// the destructor stops them.
class Plugin {
public:
    explicit Plugin(roost::sdk::Host& host) : Host_(host) {
        Host_.Log(roost::sdk::ELogLevel::Info, ROOST_PLUGIN_ID " started");
    }

    ~Plugin() = default;
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

private:
    roost::sdk::Host& Host_;
};

}  // namespace

ROOST_PLUGIN_CLASS(Plugin)
