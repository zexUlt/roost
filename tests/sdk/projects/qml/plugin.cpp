// The library side of native-qml: init writes the document with the address of
// the state and makes a host call whose callback counts. ROOST_PLUGIN_ID and
// ROOST_PLUGIN_QT_VERSION come from roost_add_plugin.
#include <roost/plugin.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>

#include "state.hpp"

namespace {

class NativeQml {
public:
    explicit NativeQml(roost::sdk::Host& host) {
        const std::string address =
            std::to_string(reinterpret_cast<std::uintptr_t>(&GetState()));
        const std::string params =
            R"({"plugin":"native-qml","document":{"stateAddress":")" + address +
            R"("}})";
        if (host.Call("store.set", params, [](roost::sdk::Reply) { Hit(); }) ==
            0) {
            throw std::runtime_error("store.set refused");
        }
    }
};

}  // namespace

ROOST_PLUGIN_CLASS(NativeQml)
