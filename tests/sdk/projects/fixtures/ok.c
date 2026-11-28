/* A plugin that does what the SDK says: on init it writes its document and
 * subscribes to the events of sessions. ROOST_PLUGIN_ID and
 * ROOST_SDK_UNSTABLE_API come from roost_add_plugin. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

#include <stddef.h>

static void on_session(void* user, const char* name, const char* payload,
                       size_t payload_size) {
    (void)user;
    (void)name;
    (void)payload;
    (void)payload_size;
}

static int32_t plugin_init(const roost_host* host, void** ctx) {
    static const char document[] =
        "{\"plugin\":\"native-ok\",\"document\":{\"initialized\":true}}";
    if (!ROOST_HAS_FIELD(host, roost_host, subscribe)) {
        return 1;
    }
    if (host->subscribe(host, "session.*", on_session, NULL) == 0) {
        return 1;
    }
    if (host->call(host, "store.set", document, sizeof document - 1, NULL,
                   NULL) == 0) {
        return 1;
    }
    *ctx = NULL;
    return 0;
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
