/* A library that calls a function nobody defines: it links (a shared library
 * may leave symbols undefined on Linux; tests/sdk_host/CMakeLists.txt asks the
 * linker of macOS for it), and the loader refuses it when all symbols are
 * resolved at load. With lazy binding it would load and crash at the call. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
int sdk_host_undefined_function(void);

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return sdk_host_undefined_function();
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
