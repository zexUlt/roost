/* A plugin whose query names another id than the manifest does. */
#undef ROOST_PLUGIN_ID
#define ROOST_PLUGIN_ID "somebody_else"
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return 0;
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
