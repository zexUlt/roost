#pragma once

#include <QByteArray>
#include <QLoggingCategory>
#include <QObject>
#include <QString>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>

#include "api/api.hpp"

namespace roost::sdk_host {

// The roost_host of one plugin (05-plugins.md, "Загрузка и рукопожатие"): the
// table the plugin gets in init and the state behind it, so that every
// callback knows who is calling from the table it receives. It is an adapter
// over the API of one window (src/api/), like the singleton Roost
// (src/qml_api/roost_singleton.cpp): there is no process-wide registry by
// plugin id, two windows of one process each have their own Host for the same
// id, and it is built over any api::Api, without QLibrary.
//
// The functions follow the rules of sdk/include/roost/plugin.h:
//   call         Dispatcher::Call with the id of the plugin (so that
//                keymap.setCommand judges the plugin). The payload is parsed
//                before call returns; bad JSON is InvalidParams, through the
//                callback. The callback comes from the event loop, never inside
//                call, also for an unknown method and for bad JSON. Returns the
//                id of the call, or 0 (and no callback) for a refusal: a closed
//                host, no method, a payload that is a null pointer with a
//                size. A callback that is NULL drops the answer.
//   subscribe    Dispatcher::Subscribe; 0 for a pattern the bus does not take,
//                for a NULL callback or after Close. The id is the plugin's
//                own: unsubscribe ignores an id that this plugin did not get.
//                May be called from the callback of the subscription.
//   publish      bus.publish; 0 once it is sent. An answer of roostd that
//                refuses it is only a warning in the log of the plugin. -1 for
//                a name under window. (the window's own events), bad JSON or a
//                closed host.
//   post_to_gui  any thread; -1 after Close.
// The others are for the GUI thread only: from another thread (in any build
// type) call and subscribe return 0, publish -1, unsubscribe does nothing, and
// the first such call logs one warning.
//   log          any thread.
// The payload of a result and of an event is JSON text, "null" for a value
// that is absent.
//
// Close cancels what the plugin has in the window: its pending calls and its
// subscriptions, and drops the functions of post_to_gui that are still queued,
// all in one step, with the QObject context all of them hang on. No callback
// runs after Close has returned, and every function but log refuses
// afterwards. The loader calls it before the plugin's shutdown and keeps the
// Host (the table) until shutdown has returned; the destructor closes too.
// Close is not for a callback of the plugin: call it from the loader.
//
// The table is valid until the owner destroys the Host, so the owner keeps
// this object until Shutdown of the plugin has returned. Not copyable or
// movable: the plugin holds its address. GUI thread, as the Api; the api must
// outlive it.
class Host : public roost_host {
public:
    // The category of the log of the plugin with this id.
    static QByteArray CategoryName(const QString& pluginId);

    Host(api::Api& api, const QString& pluginId);
    ~Host();

    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    Host(Host&&) = delete;
    Host& operator=(Host&&) = delete;

    const roost_host& Table() const { return *this; }

    // See above. Idempotent.
    void Close();
    bool IsClosed() const;

private:
    // The context of the thread of the Api, or null after Close, with the
    // check of the thread (api::CheckThread) for `function`.
    QObject* GuiContext(const char* function);
    void Warn(const QString& text) const;

    api::Api& Api_;
    const QString PluginId_;
    // The category keeps the pointer to the name.
    QByteArray CategoryName_;
    QLoggingCategory Category_;

    // The one thing of this class that another thread reaches (post_to_gui):
    // Close takes the context out under the mutex and destroys it after, so a
    // post either lands before the destruction (and is dropped with it) or is
    // refused.
    mutable std::mutex ContextMutex_;
    std::unique_ptr<QObject> Context_;
    // One warning about a call from another thread is enough.
    std::atomic<bool> WrongThreadWarned_{false};
    // The rest is for the GUI thread.
    std::uint64_t NextCall_ = 1;
    // The ids of the bus that this plugin subscribed.
    std::set<std::uint64_t> Subscriptions_;

    friend struct HostCallbacks;
};

}  // namespace roost::sdk_host
