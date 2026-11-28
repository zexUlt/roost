// The header as C++: a plugin built as a library (hidden visibility, as C++17
// and as C++23, tests/CMakeLists.txt) with the warning set of
// roost::compile_options and -Werror. sdk_layout_test loads both, so the C
// linkage of what ROOST_PLUGIN exports is checked on a real library.

#define ROOST_SDK_UNSTABLE_API
#define ROOST_PLUGIN_ID "header_cpp"
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

// Not exported: the library is built with hidden visibility, and the test
// looks this name up.
extern "C" int HeaderCppHiddenHelper();
extern "C" int HeaderCppHiddenHelper() { return 7; }

namespace {

int CONTEXT = 0;
const roost_host* HOST = nullptr;

int32_t Init(const roost_host* host, void** ctx) {
    if (!ROOST_HAS_FIELD(host, roost_host, log)) {
        return 1;
    }
    HOST = host;
    host->log(host, ROOST_LOG_INFO, "init", 4);
    *ctx = &CONTEXT;
    return HeaderCppHiddenHelper() == 7 ? 0 : 1;
}

void Shutdown(void* ctx) {
    static_cast<void>(ctx);
    HOST->log(HOST, ROOST_LOG_INFO, "shutdown", 8);
}

}  // namespace

ROOST_PLUGIN(Init, Shutdown)
