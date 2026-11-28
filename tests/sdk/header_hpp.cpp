// roost/plugin.hpp as a library (hidden visibility, as C++17 and as C++23,
// tests/CMakeLists.txt) with the warning set of roost::compile_options and
// -Werror: every function and template of the wrapper is instantiated here,
// with move-only callables, so that a warning or an error of the header at
// either standard fails the build. sdk_layout_test loads both and checks that
// the exports are the three functions of ROOST_PLUGIN and nothing else (the
// header adds no symbol). The table of that test has log only, so the
// instantiated calls are never made; what the plugin does with a real window is
// in host_calls_test (fixture cpp_ok).

#define ROOST_SDK_UNSTABLE_API
#define ROOST_PLUGIN_ID "header_hpp"
#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.hpp>

#include <memory>
#include <string>
#include <utility>

// Not exported: the library is built with hidden visibility, and the test
// looks this name up.
extern "C" int HeaderHppHiddenHelper();
extern "C" int HeaderHppHiddenHelper() { return 7; }

namespace {

// A template with a comma in its name: ROOST_PLUGIN_CLASS takes it whole.
template <class TFirst, class TSecond>
class HeaderHpp {
public:
    explicit HeaderHpp(roost::sdk::Host& host) : Host_(host) {
        Host_.Log(roost::sdk::ELogLevel::Info, "init");
        if (Host_.Table().call != nullptr) {
            UseEverything();
        }
    }

    ~HeaderHpp() { Host_.Log(roost::sdk::ELogLevel::Info, "shutdown"); }

    HeaderHpp(const HeaderHpp&) = delete;
    HeaderHpp& operator=(const HeaderHpp&) = delete;

private:
    void UseEverything() {
        auto token = std::make_unique<int>(1);
        Host_.Call("plugins.list", "{}",
                   [token = std::move(token)](roost::sdk::Reply reply) {
                       static_cast<void>(reply.Ok || *token == 1);
                   });
        Host_.Call("plugins.list");
        Subscription_ = Host_.Subscribe(
            "session.*", [this](const roost::sdk::Event& event) {
                Host_.Publish(event.Name, event.Payload);
                Subscription_.Reset();
            });
        Host_.PostToGui([token = std::make_unique<int>(2)] {});
        Host_.Publish("header_hpp.done");
        Host_.Log(roost::sdk::ELogLevel::Error, "never");
        if (Subscription_) {
            roost::sdk::Subscription moved = std::move(Subscription_);
            Subscription_ = std::move(moved);
        }
        HeaderHppHiddenHelper();
    }

    roost::sdk::Host& Host_;
    roost::sdk::Subscription Subscription_;
};

}  // namespace

ROOST_PLUGIN_CLASS(HeaderHpp<int, long>)
