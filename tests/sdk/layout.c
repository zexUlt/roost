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
#define CONSTANT(name) printf(#name " value=%llu\n", (unsigned long long)(name))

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
