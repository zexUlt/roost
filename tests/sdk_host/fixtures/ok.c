/* A plugin that does what the SDK says; built twice, as "ok" and as "twin",
 * under two ids, and with another Qt version for the Qt checks (ROOST_PLUGIN_ID
 * and ROOST_SDK_UNSTABLE_API come from roost_add_plugin). The id of each is
 * read through its own exported query, so a library that bound to the other's
 * symbols would say the wrong id. init counts: a second init in the same image
 * says #2. */
#ifndef ROOST_PLUGIN_QT_VERSION
#define ROOST_PLUGIN_QT_VERSION ""
#endif
#include <roost/plugin.h>

#include <stdio.h>

/* NOLINTBEGIN(readability-identifier-naming) */

typedef struct ok_context {
    const roost_host* host;
} ok_context;

static ok_context context;
static int init_count;

static void say(const roost_host* host, const char* what, int number) {
    char line[128];
    int size = number > 0 ? snprintf(line, sizeof line, "%s %s #%d", what,
                                     roost_plugin_query()->id, number)
                          : snprintf(line, sizeof line, "%s %s", what,
                                     roost_plugin_query()->id);
    host->log(host, ROOST_LOG_INFO, line, (size_t)size);
}

static int32_t plugin_init(const roost_host* host, void** ctx) {
    if (!ROOST_HAS_FIELD(host, roost_host, log)) {
        return 1;
    }
    context.host = host;
    *ctx = &context;
    say(host, "init", ++init_count);
    return 0;
}

static void plugin_shutdown(void* ctx) {
    const ok_context* own = (const ok_context*)ctx;
    say(own->host, "shutdown", 0);
}

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
