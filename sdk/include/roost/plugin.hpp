/*
 * roost/plugin.hpp: a C++17 wrapper over the C ABI of roost/plugin.h
 * (docs/design/05-plugins.md, "C++-обёртка"). Header only: it exports no
 * symbol of its own, the three functions of a plugin are those of ROOST_PLUGIN.
 *
 *     #define ROOST_PLUGIN_ID "hello"
 *     #define ROOST_PLUGIN_QT_VERSION ""
 *     #include <roost/plugin.hpp>
 *
 *     class Hello {
 *     public:
 *         explicit Hello(roost::sdk::Host& host) : Host_(host) {
 *             Sub_ = host.Subscribe("session.*", [this](const
 * roost::sdk::Event& e) { Host_.Log(roost::sdk::ELogLevel::Info, e.Name);
 *             });
 *             host.Call("plugins.list", {}, [](roost::sdk::Reply reply) { ...
 * });
 *         }
 *
 *     private:
 *         roost::sdk::Host& Host_;
 *         roost::sdk::Subscription Sub_;
 *     };
 *     ROOST_PLUGIN_CLASS(Hello)
 *
 * (ROOST_SDK_UNSTABLE_API is defined by roost_add_plugin while the SDK is 0.x.)
 *
 * Rules the wrapper adds to those of plugin.h:
 *  - Nothing throws across the boundary. An exception that leaves a callback
 *    (of a call, a subscription or post_to_gui) is caught and logged through
 *    Host::Log at the error level; one that leaves the constructor of the
 *    plugin class makes init fail (return 1) after the same log line.
 *  - A callable you pass is owned by the wrapper (moved in, so it may be
 *    move-only) until its callback has run, the call was refused, or the host
 *    dropped it: roost cancels the pending calls and the queued functions of a
 *    plugin without telling it, so Host keeps them and destroys what is left in
 *    its destructor. The plugin class lives inside the context that
 *    ROOST_PLUGIN_CLASS makes, and that context destroys the plugin first and
 *    the Host after it, in shutdown. So a pending callable is destroyed after
 *    the plugin class: one whose destructor touches T is undefined behaviour,
 *    and a thread of the plugin that may still run it (PostToGui from a worker)
 *    must be stopped in ~T.
 *  - A Subscription is move-only and unsubscribes when it is destroyed; that
 *    is safe in its own callback (the callable stays alive until the callback
 *    returns). One destroyed off the GUI thread hands the unsubscribe to
 *    PostToGui and takes effect when the GUI thread runs it. Keep Subscriptions
 * inside the plugin class (or destroy them before shutdown returns): the
 * roost_host* behind them is valid only until then.
 *  - Payloads go in as std::string_view of JSON (an empty one is "no params")
 *    and come out as std::string.
 *  - Threads are those of plugin.h: Call, Subscribe and Publish are for the
 *    GUI thread (as is the thread that makes the Host, in init), PostToGui and
 *    Log may be used from any thread, and so may the destruction of a
 *    Subscription (see above).
 *
 * Functions newer than SDK 0.1 are used only after
 * ROOST_HAS_FIELD(table, roost_host, <field>) says the table has them (a
 * roost older than the plugin hands over a smaller table): ROOST_PLUGIN_CLASS
 * does it for all the fields of 0.1 in init, and a wrapper function for a later
 * field checks its own.
 */
#ifndef ROOST_PLUGIN_HPP
#define ROOST_PLUGIN_HPP

// Before any include: with an older standard the errors come from deep inside
// the standard library headers. roost_add_plugin asks for C++17 itself.
#if defined(_MSVC_LANG)
#if _MSVC_LANG < 201703L
#error "roost/plugin.hpp needs C++17 or newer"
#endif
#elif __cplusplus < 201703L
#error "roost/plugin.hpp needs C++17 or newer"
#endif

#include <roost/plugin.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace roost::sdk {

// The levels of Host::Log, as ROOST_LOG_*.
enum class ELogLevel : std::int32_t {
    Debug = ROOST_LOG_DEBUG,
    Info = ROOST_LOG_INFO,
    Warning = ROOST_LOG_WARNING,
    Error = ROOST_LOG_ERROR,
};

// The error of a call (roost_error), copied.
struct Error {
    std::int32_t Code = 0;
    std::string Message;
    // JSON, or empty.
    std::string Data;
};

// The answer of a call: Ok with the result as JSON text ("null" for a value
// that is absent), or not Ok with the Failure.
struct Reply {
    bool Ok = false;
    std::string Result;
    sdk::Error Failure;
};

// An event of a subscription: its name and its payload as JSON text.
struct Event {
    std::string Name;
    std::string Payload;
};

class Host;
class Subscription;

namespace detail {

template <class TCallback>
class CallSlot;
template <class TFunction>
class PostSlot;
class SubscriptionBase;

// What the wrapper owns for the C side: a callable behind a `void* user`.
class Slot {
public:
    explicit Slot(Host& owner) noexcept : Owner_(&owner) {}
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;
    virtual ~Slot() = default;

    Host& Owner() const noexcept { return *Owner_; }

private:
    Host* Owner_;
};

// (const char*, size_t) of a payload: an empty one is (NULL, 0).
inline const char* PayloadData(std::string_view payload) noexcept {
    return payload.empty() ? nullptr : payload.data();
}

template <class TCallable, class... TArgs>
inline constexpr bool IS_CALLABLE_WITH =
    std::is_invocable_v<std::decay_t<TCallable>&, TArgs...>;

}  // namespace detail

// The functions of roost, over the roost_host* that init got. Not copyable or
// movable: pending callables point to it. ROOST_PLUGIN_CLASS makes one and
// hands it to the plugin class by reference.
class Host {
public:
    // `table` is exactly the roost_host* of init, valid until shutdown returns.
    explicit Host(const roost_host& table) noexcept : Table_(&table) {}
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    Host(Host&&) = delete;
    Host& operator=(Host&&) = delete;
    // Destroys the callables that roost dropped (see above); call it in
    // shutdown, before the table goes.
    ~Host();

    const roost_host& Table() const noexcept { return *Table_; }

    // The thread that made the Host: init runs in the GUI thread.
    std::thread::id GuiThread() const noexcept { return GuiThread_; }

    // Calls a method of the API catalogue; params is JSON, empty for none.
    // callback(Reply) runs once in the GUI thread, never inside Call, and may
    // be move-only. Returns the id of the call, or 0 when roost refused it
    // (the callback never runs and is destroyed here).
    template <class TCallback>
    std::uint64_t Call(std::string_view method, std::string_view params,
                       TCallback&& callback);
    // The same, the answer dropped.
    std::uint64_t Call(std::string_view method, std::string_view params = {});

    // Events whose name matches pattern: callback(Event) runs in the GUI
    // thread. The Subscription is empty (false) when roost refused it.
    template <class TCallback>
    Subscription Subscribe(std::string_view pattern, TCallback&& callback);

    // True when the event was sent.
    bool Publish(std::string_view name, std::string_view payload = {});

    // Any thread. Runs function() in the GUI thread; true when it is queued.
    // A function still queued when the plugin closes is destroyed unrun.
    template <class TFunction>
    bool PostToGui(TFunction&& function);

    // Any thread.
    void Log(ELogLevel level, std::string_view message) const noexcept;

private:
    template <class>
    friend class detail::CallSlot;
    template <class>
    friend class detail::PostSlot;

    // The slots of calls and queued functions that have not run yet. Guarded:
    // PostToGui is for any thread.
    void Keep(detail::Slot& slot);
    // True if the slot was still kept (and is the caller's now).
    bool Forget(detail::Slot& slot) noexcept;

    const roost_host* Table_;
    const std::thread::id GuiThread_ = std::this_thread::get_id();
    std::mutex PendingMutex_;
    std::set<detail::Slot*> Pending_;
};

// A subscription of a plugin; move-only, unsubscribes when destroyed.
class Subscription {
public:
    Subscription() noexcept = default;
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    Subscription(Subscription&& other) noexcept
        : Host_(std::exchange(other.Host_, nullptr)),
          Id_(std::exchange(other.Id_, 0)),
          Slot_(std::exchange(other.Slot_, nullptr)) {}
    Subscription& operator=(Subscription&& other) noexcept {
        if (this != &other) {
            Reset();
            Host_ = std::exchange(other.Host_, nullptr);
            Id_ = std::exchange(other.Id_, 0);
            Slot_ = std::exchange(other.Slot_, nullptr);
        }
        return *this;
    }
    ~Subscription() { Reset(); }

    explicit operator bool() const noexcept { return Slot_ != nullptr; }

    // Unsubscribes now. In the callback of this very subscription too: the
    // callable is destroyed when the callback returns. Off the GUI thread the
    // unsubscribe is handed to PostToGui (roost refuses it there, and the state
    // is not for two threads): events may still come until it runs.
    void Reset() noexcept;

private:
    friend class Host;

    Subscription(Host& host, std::uint64_t id,
                 detail::SubscriptionBase& slot) noexcept
        : Host_(&host), Id_(id), Slot_(&slot) {}

    Host* Host_ = nullptr;
    std::uint64_t Id_ = 0;
    detail::SubscriptionBase* Slot_ = nullptr;
};

namespace detail {

// What an exception that left a callback says.
inline void ReportException(const Host& host, const char* where) noexcept {
    try {
        std::string text = std::string("exception in ") + where + ": ";
        try {
            throw;
        } catch (const std::exception& exception) {
            text += exception.what();
        } catch (...) {
            text += "unknown exception";
        }
        host.Log(ELogLevel::Error, text);
    } catch (...) {
        // Nothing left to say it with.
    }
}

template <class TCallback>
class CallSlot final : public Slot {
public:
    CallSlot(Host& owner, TCallback&& callback)
        : Slot(owner), Callback_(std::move(callback)) {}

    static void Run(void* user, const char* result, std::size_t resultSize,
                    const roost_error* error) noexcept {
        // roost runs a callback only while the host is open, so the slot is
        // still kept (Host::~Host has not taken it): it is ours from here.
        auto* raw = static_cast<CallSlot*>(user);
        static_cast<void>(raw->Owner().Forget(*raw));
        const std::unique_ptr<CallSlot> self(raw);
        try {
            Reply reply;
            if (error != nullptr) {
                reply.Failure.Code = error->code;
                if (error->message != nullptr) {
                    reply.Failure.Message = error->message;
                }
                if (error->data != nullptr) {
                    reply.Failure.Data.assign(error->data, error->data_size);
                }
            } else {
                reply.Ok = true;
                if (result != nullptr) {
                    reply.Result.assign(result, resultSize);
                }
            }
            self->Callback_(std::move(reply));
        } catch (...) {
            ReportException(self->Owner(), "a call callback");
        }
    }

private:
    TCallback Callback_;
};

template <class TFunction>
class PostSlot final : public Slot {
public:
    PostSlot(Host& owner, TFunction&& function)
        : Slot(owner), Function_(std::move(function)) {}

    static void Run(void* user) noexcept {
        // As in CallSlot::Run: only an open host runs it, the slot is ours.
        auto* raw = static_cast<PostSlot*>(user);
        static_cast<void>(raw->Owner().Forget(*raw));
        const std::unique_ptr<PostSlot> self(raw);
        try {
            self->Function_();
        } catch (...) {
            ReportException(self->Owner(), "a function of PostToGui");
        }
    }

private:
    TFunction Function_;
};

// The callable of a subscription and what keeps it alive while it runs.
class SubscriptionBase : public Slot {
public:
    using Slot::Slot;

    virtual void Deliver(const char* name, const char* payload,
                         std::size_t payloadSize) = 0;

    static void Run(void* user, const char* name, const char* payload,
                    std::size_t payloadSize) noexcept {
        auto* self = static_cast<SubscriptionBase*>(user);
        ++self->Running_;
        try {
            self->Deliver(name, payload, payloadSize);
        } catch (...) {
            ReportException(self->Owner(), "a subscription callback");
        }
        --self->Running_;
        if (self->Running_ == 0 && self->Orphaned_) {
            delete self;
        }
    }

    // The Subscription lets go: delete now, or when the running callback
    // returns.
    void Release() noexcept {
        if (Running_ > 0) {
            Orphaned_ = true;
        } else {
            delete this;
        }
    }

private:
    int Running_ = 0;
    bool Orphaned_ = false;
};

// The unsubscribe of a Subscription destroyed off the GUI thread, as a function
// for PostToGui. Owns the state: it frees it when it runs (after the
// unsubscribe) and when it is destroyed unrun.
class DeferredRelease {
public:
    DeferredRelease(Host& host, std::uint64_t id,
                    SubscriptionBase& slot) noexcept
        : Host_(&host), Id_(id), Slot_(&slot) {}
    DeferredRelease(const DeferredRelease&) = delete;
    DeferredRelease& operator=(const DeferredRelease&) = delete;
    DeferredRelease(DeferredRelease&& other) noexcept
        : Host_(other.Host_),
          Id_(other.Id_),
          Slot_(std::exchange(other.Slot_, nullptr)) {}
    DeferredRelease& operator=(DeferredRelease&&) = delete;
    ~DeferredRelease() {
        if (Slot_ != nullptr) {
            Slot_->Release();
        }
    }

    void operator()();

private:
    Host* Host_;
    std::uint64_t Id_;
    SubscriptionBase* Slot_;
};

template <class TCallback>
class SubscriptionState final : public SubscriptionBase {
public:
    SubscriptionState(Host& owner, TCallback&& callback)
        : SubscriptionBase(owner), Callback_(std::move(callback)) {}

    void Deliver(const char* name, const char* payload,
                 std::size_t payloadSize) override {
        Event event;
        event.Name = name;
        if (payload != nullptr) {
            event.Payload.assign(payload, payloadSize);
        }
        Callback_(std::move(event));
    }

private:
    TCallback Callback_;
};

}  // namespace detail

inline Host::~Host() {
    // Taken out under the lock, destroyed outside it: a destructor of a
    // callable may do anything.
    std::set<detail::Slot*> left;
    {
        const std::scoped_lock lock(PendingMutex_);
        left.swap(Pending_);
    }
    for (detail::Slot* slot : left) {
        delete slot;
    }
}

inline void Host::Keep(detail::Slot& slot) {
    const std::scoped_lock lock(PendingMutex_);
    Pending_.insert(&slot);
}

inline bool Host::Forget(detail::Slot& slot) noexcept {
    const std::scoped_lock lock(PendingMutex_);
    return Pending_.erase(&slot) != 0;
}

template <class TCallback>
std::uint64_t Host::Call(std::string_view method, std::string_view params,
                         TCallback&& callback) {
    static_assert(detail::IS_CALLABLE_WITH<TCallback, Reply>,
                  "the callback of Call takes a roost::sdk::Reply");
    using Slot = detail::CallSlot<std::decay_t<TCallback>>;
    auto slot = std::make_unique<Slot>(
        *this, std::decay_t<TCallback>(std::forward<TCallback>(callback)));
    const std::string method8(method);
    // Kept before the call, so that no answer can find it missing.
    Keep(*slot);
    const std::uint64_t id =
        Table_->call(Table_, method8.c_str(), detail::PayloadData(params),
                     params.size(), &Slot::Run, slot.get());
    if (id == 0) {
        // Not kept any more means ~Host took it (it deletes it): not ours.
        if (!Forget(*slot)) {
            static_cast<void>(slot.release());
        }
        return 0;
    }
    static_cast<void>(slot.release());
    return id;
}

inline std::uint64_t Host::Call(std::string_view method,
                                std::string_view params) {
    const std::string method8(method);
    return Table_->call(Table_, method8.c_str(), detail::PayloadData(params),
                        params.size(), nullptr, nullptr);
}

template <class TCallback>
Subscription Host::Subscribe(std::string_view pattern, TCallback&& callback) {
    static_assert(detail::IS_CALLABLE_WITH<TCallback, Event>,
                  "the callback of Subscribe takes a roost::sdk::Event");
    using State = detail::SubscriptionState<std::decay_t<TCallback>>;
    auto state = std::make_unique<State>(
        *this, std::decay_t<TCallback>(std::forward<TCallback>(callback)));
    const std::string pattern8(pattern);
    const std::uint64_t id = Table_->subscribe(
        Table_, pattern8.c_str(), &detail::SubscriptionBase::Run, state.get());
    if (id == 0) {
        return {};
    }
    return Subscription(*this, id, *state.release());
}

inline bool Host::Publish(std::string_view name, std::string_view payload) {
    const std::string name8(name);
    return Table_->publish(Table_, name8.c_str(), detail::PayloadData(payload),
                           payload.size()) == 0;
}

template <class TFunction>
bool Host::PostToGui(TFunction&& function) {
    static_assert(detail::IS_CALLABLE_WITH<TFunction>,
                  "the function of PostToGui takes no arguments");
    using Slot = detail::PostSlot<std::decay_t<TFunction>>;
    auto slot = std::make_unique<Slot>(
        *this, std::decay_t<TFunction>(std::forward<TFunction>(function)));
    Keep(*slot);
    if (Table_->post_to_gui(Table_, &Slot::Run, slot.get()) != 0) {
        // From another thread ~Host may have taken the slot already.
        if (!Forget(*slot)) {
            static_cast<void>(slot.release());
        }
        return false;
    }
    static_cast<void>(slot.release());
    return true;
}

inline void Host::Log(ELogLevel level,
                      std::string_view message) const noexcept {
    Table_->log(Table_, static_cast<std::int32_t>(level),
                message.empty() ? "" : message.data(), message.size());
}

namespace detail {

inline void DeferredRelease::operator()() {
    Host_->Table().unsubscribe(&Host_->Table(), Id_);
    std::exchange(Slot_, nullptr)->Release();
}

}  // namespace detail

inline void Subscription::Reset() noexcept {
    if (Slot_ == nullptr) {
        return;
    }
    Host* host = std::exchange(Host_, nullptr);
    const std::uint64_t id = std::exchange(Id_, 0);
    detail::SubscriptionBase* slot = std::exchange(Slot_, nullptr);
    if (std::this_thread::get_id() == host->GuiThread()) {
        host->Table().unsubscribe(&host->Table(), id);
        slot->Release();
        return;
    }
    // Another thread: unsubscribe is refused there, and the state is not for
    // two threads (a callback may be running in the GUI thread). The release
    // goes to the GUI thread. If the function is dropped unrun (the host
    // closed), no event can come any more, so its destructor frees the state.
    // And if PostToGui refuses (-1: the host is closed), the function is
    // destroyed at once, with the same result.
    host->PostToGui(detail::DeferredRelease(*host, id, *slot));
}

namespace detail {

// The context of a plugin class: the Host first, so that it is destroyed
// after the plugin that points to it.
template <class TPlugin>
struct Context {
    explicit Context(const roost_host& table) : Roost(table), Plugin(Roost) {}

    Host Roost;
    TPlugin Plugin;
};

template <class TPlugin>
std::int32_t InitPlugin(const roost_host* table, void** ctx) noexcept {
    // Every field of SDK 0.1, the last one included.
    if (table == nullptr || !ROOST_HAS_FIELD(table, roost_host, log)) {
        return 1;
    }
    // A constructor that throws is logged through a Host of its own: the one
    // of the context is gone by then.
    try {
        *ctx = new Context<TPlugin>(*table);
        return 0;
    } catch (...) {
        const Host reporter(*table);
        ReportException(reporter, "the constructor of the plugin");
        return 1;
    }
}

template <class TPlugin>
void ShutdownPlugin(void* ctx) noexcept {
    delete static_cast<Context<TPlugin>*>(ctx);
}

}  // namespace detail

}  // namespace roost::sdk

/*
 * ROOST_PLUGIN_CLASS(T): the three functions of ROOST_PLUGIN around a class T.
 * init makes a T from `roost::sdk::Host&` (new T(host)); shutdown destroys it.
 * ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION are defined before it, as for
 * ROOST_PLUGIN. Once, at file scope, without a trailing semicolon. T may be a
 * template-id with commas (ROOST_PLUGIN_CLASS(Plugin<A, B>)).
 */
#define ROOST_PLUGIN_CLASS(...)                                           \
    namespace {                                                           \
    std::int32_t RoostInitPluginClass(const roost_host* table,            \
                                      void** ctx) noexcept {              \
        return ::roost::sdk::detail::InitPlugin<__VA_ARGS__>(table, ctx); \
    }                                                                     \
    void RoostShutdownPluginClass(void* ctx) noexcept {                   \
        ::roost::sdk::detail::ShutdownPlugin<__VA_ARGS__>(ctx);           \
    }                                                                     \
    }                                                                     \
    ROOST_PLUGIN(RoostInitPluginClass, RoostShutdownPluginClass)

#endif /* ROOST_PLUGIN_HPP */
