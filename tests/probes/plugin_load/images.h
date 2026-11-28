// The loaded images whose path contains a needle, for host.c and qthost.cc:
// _dyld_image_count on macOS, dl_iterate_phdr on Linux. Plain C, so that both
// can include it.
#ifndef ROOST_PROBE_PLUGIN_LOAD_IMAGES_H
#define ROOST_PROBE_PLUGIN_LOAD_IMAGES_H

#include <stdio.h>
#include <string.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#else
#include <link.h>
#endif

#define PROBE_PATHS_SIZE 4096

// The path of QtCore in the loaded images: QtCore.framework, libQt6Core.so.6.
#ifdef __APPLE__
#define PROBE_QTCORE "QtCore"
#else
#define PROBE_QTCORE "libQt6Core"
#endif

struct ProbeImages {
    const char* Needle;
    int Count;
    char Paths[PROBE_PATHS_SIZE];
};

static void ProbeAddImage(struct ProbeImages* images, const char* name) {
    if (name == NULL || strstr(name, images->Needle) == NULL) {
        return;
    }
    ++images->Count;
    strncat(images->Paths, name, PROBE_PATHS_SIZE - strlen(images->Paths) - 2);
    strncat(images->Paths, ";", PROBE_PATHS_SIZE - strlen(images->Paths) - 1);
}

#ifndef __APPLE__
static int ProbeVisitImage(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size;
    ProbeAddImage((struct ProbeImages*)data, info->dlpi_name);
    return 0;
}
#endif

// Prints "images(<needle>): <n> <path>;<path>;" of the images whose path
// contains `needle`.
static void PrintImages(const char* needle) {
    struct ProbeImages images = {needle, 0, ""};
#ifdef __APPLE__
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
        ProbeAddImage(&images, _dyld_get_image_name(i));
    }
#else
    dl_iterate_phdr(ProbeVisitImage, &images);
#endif
    printf("images(%s): %d %s\n", needle, images.Count, images.Paths);
    fflush(stdout);
}

#endif
