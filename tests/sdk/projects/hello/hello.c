/* The smallest plugin: it does nothing. */
/* ROOST_PLUGIN_ID and ROOST_SDK_UNSTABLE_API come from roost_add_plugin. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return 0;
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
