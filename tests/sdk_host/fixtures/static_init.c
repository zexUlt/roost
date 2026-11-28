/* A plugin whose library does something when it is loaded: the static
 * initializer writes the file named by ROOST_FIXTURE_LOADED_FILE. A test that
 * finds no file knows the library was never opened. The id comes from
 * roost_add_plugin. */
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

#include <stdio.h>
#include <stdlib.h>

/* NOLINTBEGIN(readability-identifier-naming) */
__attribute__((constructor)) static void written_at_load(void) {
    const char* path = getenv("ROOST_FIXTURE_LOADED_FILE");
    FILE* file = path != NULL ? fopen(path, "w") : NULL;
    if (file != NULL) {
        fputs("loaded\n", file);
        fclose(file);
    }
}

static int32_t plugin_init(const roost_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return 0;
}

static void plugin_shutdown(void* ctx) { (void)ctx; }

ROOST_PLUGIN(plugin_init, plugin_shutdown)
/* NOLINTEND(readability-identifier-naming) */
