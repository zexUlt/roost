/* A plugin whose init refuses. shutdown must not run after that: it would log
 * "shutdown", which the test looks for. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
static const roost_host* the_host;

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)ctx;
    the_host = host;
    host->log(host, ROOST_LOG_INFO, "init refuses", 12);
    return 3;
}

static void plugin_shutdown(void* ctx) {
    (void)ctx;
    the_host->log(the_host, ROOST_LOG_INFO, "shutdown", 8);
}

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
