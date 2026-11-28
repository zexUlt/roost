// The host that has QtCore loaded (it links it) and loads the library through
// QLibrary, as the window loads a native plugin. Prints what host.c prints.
//
// Usage: qthost <library>
#include <QtCore/QLibrary>
#include <QtCore/QString>

#include <cstdio>

extern "C" {
#include "images.h"
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: qthost <library>\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("host Qt: %s\n", qVersion());
    PrintImages(PROBE_QTCORE);
    QLibrary library(QString::fromLocal8Bit(argv[1]));
    if (!library.load()) {
        std::printf("dlopen: error %s\n",
                    library.errorString().toLocal8Bit().constData());
    } else {
        std::printf("dlopen: ok\n");
        using CallFunction = const char* (*)();
        auto call =
            reinterpret_cast<CallFunction>(library.resolve("probe_call"));
        std::printf("call: %s\n", call != nullptr ? call() : "(no probe_call)");
    }
    PrintImages(PROBE_QTCORE);
    return 0;
}
