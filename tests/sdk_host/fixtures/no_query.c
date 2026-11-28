/* A library that exports init and shutdown but not roost_plugin_query. */
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT int32_t
roost_plugin_init(const roost_host* host, void** ctx) ROOST_NOEXCEPT {
    (void)host;
    (void)ctx;
    return 0;
}

ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT void roost_plugin_shutdown(void* ctx)
    ROOST_NOEXCEPT {
    (void)ctx;
}
/* NOLINTEND(readability-identifier-naming) */
