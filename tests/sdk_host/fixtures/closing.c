/* A plugin that asks the host for things in shutdown. The window closes the
 * host before shutdown (Host::Close), so every function that would leave
 * something pending refuses: subscribe and call return 0, post_to_gui -1.
 * shutdown logs the three results, and the callbacks log "late callback",
 * which must never come. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

#include <stdio.h>

/* NOLINTBEGIN(readability-identifier-naming) */
static const roost_host* the_host;

static void say(const char* line, int size) {
    the_host->log(the_host, ROOST_LOG_INFO, line, (size_t)size);
}

static void late_call(void* user, const char* result, size_t result_size,
                      const roost_error* error) {
    (void)user;
    (void)result;
    (void)result_size;
    (void)error;
    say("late callback", 13);
}

static void late_event(void* user, const char* name, const char* payload,
                       size_t payload_size) {
    (void)user;
    (void)name;
    (void)payload;
    (void)payload_size;
    say("late callback", 13);
}

static void late_post(void* user) {
    (void)user;
    say("late callback", 13);
}

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)ctx;
    the_host = host;
    say("init closing", 12);
    return 0;
}

static void plugin_shutdown(void* ctx) {
    (void)ctx;
    char line[128];
    const unsigned long long subscribed =
        the_host->subscribe(the_host, "window.*", &late_event, NULL);
    const unsigned long long called =
        the_host->call(the_host, "plugins.list", NULL, 0, &late_call, NULL);
    const int posted = the_host->post_to_gui(the_host, &late_post, NULL);
    const int size = snprintf(line, sizeof line,
                              "shutdown closing subscribe=%llu call=%llu "
                              "post=%d",
                              subscribed, called, posted);
    say(line, size);
}

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
