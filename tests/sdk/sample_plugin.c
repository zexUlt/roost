/* A plugin written the way the SDK says, in C: what ROOST_PLUGIN exports and
 * what roost_plugin_query answers (sdk_layout_test loads it). Built twice, the
 * second time with another ROOST_PLUGIN_ID, to load two plugins into one
 * process. */
#define ROOST_SDK_UNSTABLE_API
#ifndef ROOST_PLUGIN_ID
#define ROOST_PLUGIN_ID "sample"
#endif
#define ROOST_PLUGIN_QT_VERSION "6.8"
#include <roost/plugin.h>

/* The names are the snake_case of C and of the SDK, as a plugin author writes
 * them, not the CamelCase of the project. */
/* NOLINTBEGIN(readability-identifier-naming) */

typedef struct sample_context {
    const roost_host* host;
} sample_context;

static sample_context context;

/* Not exported: the library is built with hidden visibility, and the test
 * looks this name up. */
int sample_hidden_helper(void);
int sample_hidden_helper(void) { return 7; }

static int32_t plugin_init(const roost_host* host, void** ctx) {
    if (!ROOST_HAS_FIELD(host, roost_host, log)) {
        return 1;
    }
    context.host = host;
    host->log(host, ROOST_LOG_INFO, "init", 4);
    *ctx = &context;
    return sample_hidden_helper() == 7 ? 0 : 1;
}

static void plugin_shutdown(void* ctx) {
    const sample_context* own = (const sample_context*)ctx;
    own->host->log(own->host, ROOST_LOG_INFO, "shutdown", 8);
}

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
