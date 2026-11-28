/* The ABI surface of the SDK for abidiff (tools/check_sdk_abi.sh). abidiff
 * compares the types a library's exported functions reach, so each public
 * struct of roost/plugin.h gets one exported function taking a pointer to it.
 * A new public struct gets its function here. The library is never run. */
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#define ROOST_ABI_SURFACE(type)                                      \
    ROOST_PLUGIN_EXPORT void roost_abi_surface_##type(type* value) { \
        (void)value;                                                 \
    }

ROOST_ABI_SURFACE(roost_plugin_info)
ROOST_ABI_SURFACE(roost_error)
ROOST_ABI_SURFACE(roost_host)
