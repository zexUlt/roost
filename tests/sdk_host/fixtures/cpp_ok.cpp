// A plugin on the C++ wrapper (sdk/include/roost/plugin.hpp), built as "cpp_ok"
// and, with CPP_THROWS, as "cpp_throws" (a constructor that throws), with
// CPP_THROWS_AFTER_CALL as "cpp_throws_after_call" (it throws after a call and
// a queued function are pending). Every effect is visible from the window: the
// plugin answers on the bus, as events named cppok.*, and through its log
// (roost.plugin.<id>), which host_calls_test reads. Nothing here is a mock: the
// table is the one of a real Host over the API of a window.

#define ROOST_PLUGIN_QT_VERSION ""
#include <roost/plugin.hpp>

#include <climits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

using roost::sdk::ELogLevel;
using roost::sdk::Event;
using roost::sdk::Host;
using roost::sdk::Reply;
using roost::sdk::Subscription;

// A callable that says when it runs and when it is destroyed, so that the
// test sees what became of it: it ran, it was refused or the host dropped it.
class Sentinel {
public:
    Sentinel(Host& host, std::string name)
        : Host_(&host), Name_(std::move(name)) {}
    Sentinel(const Sentinel&) = delete;
    Sentinel& operator=(const Sentinel&) = delete;
    Sentinel(Sentinel&& other) noexcept
        : Host_(std::exchange(other.Host_, nullptr)),
          Name_(std::move(other.Name_)) {}
    Sentinel& operator=(Sentinel&&) = delete;
    ~Sentinel() {
        if (Host_ != nullptr) {
            Host_->Log(ELogLevel::Info, "sentinel " + Name_ + " destroyed");
        }
    }

    void Ran() const {
        Host_->Log(ELogLevel::Info, "sentinel " + Name_ + " ran");
    }

private:
    Host* Host_;
    std::string Name_;
};

class CppOk {
public:
    explicit CppOk(Host& host) : Host_(host) {
        Host_.Log(ELogLevel::Info, "init");
        volatile int ubProof = INT_MAX;  // TEMPORARY: UB proof
        ubProof = ubProof + 1;

        // An event in, an event out: subscribe and publish.
        Echo_ = Host_.Subscribe("cppok.in", [this](const Event& event) {
            Host_.Publish("cppok.heard", R"({"name":")" + event.Name +
                                             R"(","payload":)" + event.Payload +
                                             "}");
        });
        // A Subscription may be destroyed from its own callback.
        // The callable lives until the callback returns: its sentinel says
        // when it is destroyed.
        Drop_ = Host_.Subscribe(
            "cppok.drop",
            [this, sentinel = Sentinel(Host_, "drop")](const Event&) {
                Drop_.Reset();
                Host_.Publish("cppok.dropped", "1");
                Host_.Log(ELogLevel::Info, "drop callback returns");
            });
        // An exception in a callback is logged and goes no further.
        Throw_ = Host_.Subscribe("cppok.throw", [](const Event&) {
            throw std::runtime_error("boom");
        });
        // The destructor of a Subscription unsubscribes: the one of a local.
        Scope_ = Host_.Subscribe("cppok.scope", [this](const Event&) {
            {
                const Subscription local =
                    Host_.Subscribe("cppok.local", [this](const Event&) {
                        Host_.Publish("cppok.local_heard", "1");
                    });
                Host_.Publish("cppok.local_open", local ? "true" : "false");
            }
        });
        // And a move assignment does the same to the one it replaces.
        Kept_ = Host_.Subscribe("cppok.kept", [this](const Event&) {
            Host_.Publish("cppok.kept_heard", "1");
        });
        Replace_ = Host_.Subscribe("cppok.replace", [this](const Event&) {
            Kept_ = Subscription();
            Host_.Publish("cppok.replaced", "1");
        });
        // A Subscription destroyed in another thread: the release goes to the
        // GUI thread, the plugin hears nothing more of it.
        Off_ = Host_.Subscribe("cppok.off", [this](const Event&) {
            Host_.Publish("cppok.off_heard", "1");
        });
        OffDestroy_ =
            Host_.Subscribe("cppok.off_destroy", [this](const Event&) {
                std::thread([this] { Off_ = Subscription(); }).join();
                Host_.Publish("cppok.off_destroyed", "1");
            });

#ifdef CPP_THROWS
        throw std::runtime_error("the constructor failed");
#endif

        // A call with a move-only callable; its result goes out as an event.
        Host_.Call("plugins.list", {},
                   [this, sentinel = Sentinel(Host_, "call")](Reply reply) {
                       sentinel.Ran();
                       Host_.Publish("cppok.call",
                                     reply.Ok ? reply.Result : "null");
                   });
        // A failure of a call: its code goes out.
        Host_.Call("no.such", {}, [this](Reply reply) {
            Host_.Publish("cppok.failed",
                          std::to_string(reply.Ok ? 0 : reply.Failure.Code));
        });
        // A call whose callback throws.
        Host_.Call("plugins.list", {},
                   [](Reply) { throw std::runtime_error("call boom"); });
        // A call whose answer is dropped.
        Host_.Call("plugins.list");

        // post_to_gui, and one whose function throws.
        const bool queued =
            Host_.PostToGui([this, sentinel = Sentinel(Host_, "post")] {
                sentinel.Ran();
                Host_.Publish("cppok.posted", "1");
            });
        Host_.Log(ELogLevel::Info, queued ? "post queued" : "post refused");
        Host_.PostToGui([] { throw std::runtime_error("post boom"); });

#ifdef CPP_THROWS_AFTER_CALL
        throw std::runtime_error("the constructor failed late");
#endif

        // From another thread.
        Poster_ = std::thread([this] {
            Host_.PostToGui([this] { Host_.Publish("cppok.thread", "1"); });
        });
    }

    CppOk(const CppOk&) = delete;
    CppOk& operator=(const CppOk&) = delete;

    ~CppOk() {
        if (Poster_.joinable()) {
            Poster_.join();
        }
        // After the host is closed everything refuses, and what the plugin
        // passed is destroyed at once.
        const uint64_t call = Host_.Call(
            "plugins.list", {},
            [sentinel = Sentinel(Host_, "refused")](Reply) { sentinel.Ran(); });
        const bool subscribed = static_cast<bool>(
            Host_.Subscribe("cppok.late", [](const Event&) {}));
        const bool published = Host_.Publish("cppok.late", "1");
        const bool posted = Host_.PostToGui([] {});
        Host_.Log(ELogLevel::Info,
                  "shutdown call=" + std::to_string(call) +
                      " subscribe=" + std::to_string(subscribed) +
                      " publish=" + std::to_string(published) +
                      " post=" + std::to_string(posted));
    }

private:
    Host& Host_;
    Subscription Echo_;
    Subscription Drop_;
    Subscription Throw_;
    Subscription Scope_;
    Subscription Kept_;
    Subscription Replace_;
    Subscription Off_;
    Subscription OffDestroy_;
    std::thread Poster_;
};

}  // namespace

ROOST_PLUGIN_CLASS(CppOk)
