// The host of the probe: dlopen()s each --preload path (RTLD_GLOBAL), then the
// library, and prints what happened, so that tests/probes/plugin_load/run.sh
// can put it in a table.
//
//   dlopen: ok | dlopen: error <dlerror()>
//   call: <what probe_call() of the library returned>
//   images(QtCore): <n> <paths>
//
// Usage: host [--preload <path>]... <library>
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include "images.h"

int main(int argc, char** argv) {
    int arg = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    while (arg + 1 < argc && strcmp(argv[arg], "--preload") == 0) {
        void* handle = dlopen(argv[arg + 1], RTLD_NOW | RTLD_GLOBAL);
        printf("preload %s: %s\n", argv[arg + 1],
               handle != NULL ? "ok" : dlerror());
        arg += 2;
    }
    if (arg + 1 != argc) {
        fprintf(stderr, "usage: host [--preload <path>]... <library>\n");
        return 2;
    }
    PrintImages(PROBE_QTCORE);
    void* handle = dlopen(argv[arg], RTLD_NOW | RTLD_LOCAL);
    if (handle == NULL) {
        printf("dlopen: error %s\n", dlerror());
    } else {
        printf("dlopen: ok\n");
        const char* (*call)(void) =
            (const char* (*)(void))dlsym(handle, "probe_call");
        printf("call: %s\n", call != NULL ? call() : "(no probe_call)");
    }
    PrintImages(PROBE_QTCORE);
    return 0;
}
