/* A plugin built with the next minor of the SDK: its query says so. Written by
 * hand, as ROOST_PLUGIN pins the minor of this header. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT const roost_plugin_info*
roost_plugin_query(void) ROOST_NOEXCEPT {
    static const roost_plugin_info info = {sizeof(roost_plugin_info),
                                           ROOST_SDK_VERSION_MAJOR,
                                           ROOST_SDK_VERSION_MINOR + 1,
                                           ROOST_PLUGIN_ID,
                                           ROOST_PLUGIN_QT_VERSION,
                                           ROOST_ENCODING_JSON,
                                           0};
    return &info;
}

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
