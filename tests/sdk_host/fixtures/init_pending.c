/* A plugin whose init asks the host for a call and a queued function and then
 * refuses. The window closes the host when init returns non-zero, so neither
 * callback may run: they log "late callback", which must never come. shutdown
 * logs too, and must not run either. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

/* NOLINTBEGIN(readability-identifier-naming) */
static const roost_host* the_host;

static void say(const char* line, size_t size) {
    the_host->log(the_host, ROOST_LOG_INFO, line, size);
}

static void late_call(void* user, const char* result, size_t result_size,
                      const roost_error* error) {
    (void)user;
    (void)result;
    (void)result_size;
    (void)error;
    say("late callback", 13);
}

static void late_post(void* user) {
    (void)user;
    say("late callback", 13);
}

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)ctx;
    the_host = host;
    say("init pending", 12);
    if (host->call(host, "plugins.list", NULL, 0, &late_call, NULL) == 0 ||
        host->post_to_gui(host, &late_post, NULL) != 0) {
        return 2;
    }
    return 1;
}

static void plugin_shutdown(void* ctx) {
    (void)ctx;
    say("shutdown", 8);
}

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
