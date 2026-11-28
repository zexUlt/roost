// The native library of the notifications plugin, loaded by the window before
// the QML of the plugin (docs/design/05-plugins.md). It is empty for now: it
// proves the way a library of a built-in plugin is built through the SDK,
// laid out, shipped and loaded. ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION
// come from roost_add_plugin (CMakeLists.txt).
#include <roost/plugin.h>

namespace {

int32_t Init(const roost_host* host, void** ctx) {
    static_cast<void>(host);
    static_cast<void>(ctx);
    return 0;
}

void Shutdown(void* ctx) { static_cast<void>(ctx); }

}  // namespace

ROOST_PLUGIN(Init, Shutdown)
