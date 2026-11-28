/* A library with a dependency that is not there at run time: tests/CMakeLists
 * links it against a library in a directory the loader does not search. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
int sdk_host_missing_dependency(void);

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return sdk_host_missing_dependency();
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
