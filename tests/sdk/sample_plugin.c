/* A plugin written the way the SDK says, in C: what ROOST_PLUGIN exports and
 * what roost_plugin_query answers (sdk_layout_test loads it). */
#define ROOST_SDK_UNSTABLE_API
#define ROOST_PLUGIN_ID "sample"
#define ROOST_PLUGIN_QT_VERSION "6.8"
#include <roost/plugin.h>

typedef struct SampleContext {
    const roost_host* Host;
} SampleContext;

static SampleContext CONTEXT;

static int32_t Init(const roost_host* host, void** ctx) {
    CONTEXT.Host = host;
    host->log(host, ROOST_LOG_INFO, "init", 4);
    *ctx = &CONTEXT;
    return 0;
}

static void Shutdown(void* ctx) {
    const SampleContext* own = (const SampleContext*)ctx;
    own->Host->log(own->Host, ROOST_LOG_INFO, "shutdown", 8);
}

ROOST_PLUGIN(Init, Shutdown)
