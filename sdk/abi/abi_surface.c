/* The ABI surface of the SDK for abidiff (tools/check_sdk_abi.sh). abidiff
 * compares the types and functions a library exports, so the library exports
 * what the header defines: the three functions of a plugin, one function per
 * public struct of roost/plugin.h taking a pointer to it, and one per
 * roost_plugin_*_fn typedef taking a value of it. A new public struct or
 * function typedef gets its line here: the self-test of the script checks it.
 * The library is never run. */
#define ROOST_SDK_UNSTABLE_API
#define ROOST_PLUGIN_ID "abi"
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return 0;
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)

#define ROOST_ABI_SURFACE(type)                                      \
    ROOST_PLUGIN_EXPORT void roost_abi_surface_##type(type* value) { \
        (void)value;                                                 \
    }

#define ROOST_ABI_SURFACE_FN(type)                                  \
    ROOST_PLUGIN_EXPORT void roost_abi_surface_##type(type value) { \
        (void)value;                                                \
    }

ROOST_ABI_SURFACE(roost_plugin_info)
ROOST_ABI_SURFACE(roost_error)
ROOST_ABI_SURFACE(roost_host)

ROOST_ABI_SURFACE_FN(roost_plugin_query_fn)
ROOST_ABI_SURFACE_FN(roost_plugin_init_fn)
ROOST_ABI_SURFACE_FN(roost_plugin_shutdown_fn)
