/* A plugin whose query answers with one field broken: INFO_TINY, INFO_OLD,
 * INFO_NO_ID and INFO_ENCODING come from the CMake target. Written by hand, as
 * ROOST_PLUGIN fills the struct in the way the SDK says. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

#include <stddef.h>

/* INFO_TINY: struct_size does not even cover the id. INFO_OLD: it covers the
 * frozen prefix and the id but not the last field of SDK 0.1. */
#if defined(INFO_TINY)
#define INFO_STRUCT_SIZE 8
#elif defined(INFO_OLD)
#define INFO_STRUCT_SIZE offsetof(roost_plugin_info, qt_version)
#else
#define INFO_STRUCT_SIZE sizeof(roost_plugin_info)
#endif
#ifdef INFO_NO_ID
#undef ROOST_PLUGIN_ID
#define ROOST_PLUGIN_ID NULL
#endif
#ifndef INFO_ENCODING
#define INFO_ENCODING ROOST_ENCODING_JSON
#endif

/* NOLINTBEGIN(readability-identifier-naming) */
ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT const roost_plugin_info*
roost_plugin_query(void) ROOST_NOEXCEPT {
    static const roost_plugin_info info = {INFO_STRUCT_SIZE,
                                           ROOST_SDK_VERSION_MAJOR,
                                           ROOST_SDK_VERSION_MINOR,
                                           ROOST_PLUGIN_ID,
                                           ROOST_PLUGIN_QT_VERSION,
                                           INFO_ENCODING,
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
