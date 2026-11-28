/* Prints the layout of every public struct of roost/plugin.h, one fact per
 * line, for sdk_layout_test to compare with tests/fixtures/sdk/layout-0.1.txt.
 * A C program on purpose: the ABI is the one the C compiler gives. */
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <stdalign.h>
#include <stddef.h>
#include <stdio.h>

#define TYPE(type) \
    printf(#type " size=%zu align=%zu\n", sizeof(type), alignof(type))
#define FIELD(type, field)                                                   \
    printf(#type "." #field " offset=%zu size=%zu\n", offsetof(type, field), \
           sizeof(((type*)0)->field))

/* The last field the fixture knows ends at sizeof, rounded to the alignment:
 * a field appended to the struct without a line in the fixture (and here)
 * grows sizeof, or fills trailing padding that the struct must not have, and
 * the build stops. */
#define LAST_FIELD_ENDS_AT_SIZEOF(type, field)                           \
    _Static_assert(((offsetof(type, field) + sizeof(((type*)0)->field) + \
                     alignof(type) - 1) /                                \
                    alignof(type)) *                                     \
                           alignof(type) ==                              \
                       sizeof(type),                                     \
                   #type                                                 \
                   ": the last field is not the last field of the "      \
                   "fixture, or the struct has trailing padding")
#define CONSTANT(name) printf(#name " value=%llu\n", (unsigned long long)(name))

LAST_FIELD_ENDS_AT_SIZEOF(roost_plugin_info, reserved);
LAST_FIELD_ENDS_AT_SIZEOF(roost_error, data_size);
LAST_FIELD_ENDS_AT_SIZEOF(roost_host, log);

int main(void) {
    CONSTANT(ROOST_SDK_VERSION_MAJOR);
    CONSTANT(ROOST_SDK_VERSION_MINOR);
    CONSTANT(ROOST_ENCODING_JSON);
    CONSTANT(ROOST_LOG_DEBUG);
    CONSTANT(ROOST_LOG_INFO);
    CONSTANT(ROOST_LOG_WARNING);
    CONSTANT(ROOST_LOG_ERROR);

    TYPE(roost_plugin_info);
    FIELD(roost_plugin_info, struct_size);
    FIELD(roost_plugin_info, sdk_major);
    FIELD(roost_plugin_info, sdk_minor);
    FIELD(roost_plugin_info, id);
    FIELD(roost_plugin_info, qt_version);
    FIELD(roost_plugin_info, encoding);
    FIELD(roost_plugin_info, reserved);

    TYPE(roost_error);
    FIELD(roost_error, code);
    FIELD(roost_error, message);
    FIELD(roost_error, data);
    FIELD(roost_error, data_size);

    TYPE(roost_host);
    FIELD(roost_host, struct_size);
    FIELD(roost_host, sdk_minor);
    FIELD(roost_host, call);
    FIELD(roost_host, subscribe);
    FIELD(roost_host, unsubscribe);
    FIELD(roost_host, publish);
    FIELD(roost_host, post_to_gui);
    FIELD(roost_host, log);
    return 0;
}
