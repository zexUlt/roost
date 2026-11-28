// The header as C++: compiled with the warning set of roost::compile_options
// and -Werror, as C++17 and as C++23 (tests/CMakeLists.txt).

#define ROOST_SDK_UNSTABLE_API
#define ROOST_PLUGIN_ID "header_cpp"
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.h>

namespace {

int32_t Init(const roost_host* host, void** ctx) {
    *ctx = nullptr;
    if (host->struct_size < sizeof(roost_host)) {
        return 1;
    }
    host->log(host, ROOST_LOG_INFO, "up", 2);
    return 0;
}

void Shutdown(void* ctx) { static_cast<void>(ctx); }

}  // namespace

ROOST_PLUGIN(Init, Shutdown)
