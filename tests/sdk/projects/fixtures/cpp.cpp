// A plugin on the C++ wrapper of the installed SDK: on init it writes its
// document, as native-ok does. ROOST_PLUGIN_ID and ROOST_SDK_UNSTABLE_API come
// from roost_add_plugin.
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.hpp>

#include <stdexcept>

namespace {

class NativeCpp {
public:
    explicit NativeCpp(roost::sdk::Host& host) {
        if (host.Call("store.set", R"({"plugin":"native-cpp","document":)"
                                   R"({"initialized":true}})") == 0) {
            throw std::runtime_error("store.set refused");
        }
    }
};

}  // namespace

ROOST_PLUGIN_CLASS(NativeCpp)
