#pragma once

#include <QFuture>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>

#include <expected>
#include <map>

#include "api/bus_service.hpp"
#include "core/rpc.hpp"

namespace roost::api {

class CommandService;
class KeymapService;
class PluginService;
class SessionService;
class StoreService;

// The methods of design.md §4 that a plugin may call, by name: the one table
// that the QML singletons and the host of the C SDK are adapters over. It is
// rpc::Dispatcher's method table without the bytes: a name, a JSON value of
// params, a future of rpc::Result.
//
// Exposed: sessions.list, plugins.list, plugins.reload, store.get, store.set,
// store.patch, commands.run, keymap.get, keymap.setCommand,
// keymap.resetCommand, bus.publish. keymap.setCommand and keymap.resetCommand
// take the commands that the calling plugin declares in its
// `contributes.commands` (as plugins.list says them), not the commands whose id
// merely begins with its id; the window, which calls with no plugin, takes any.
// Api adds shell.spawn, shell.kill and shells.list, which go to roostd as they
// are (an `{agent: "shell", session: id}` session.open then shows the shell).
// Not exposed: hello and session.open, session.resize and session.close, which
// belong to the window itself. Subscribing takes a callback, so it is a pair of
// methods here and not a by-name call.
//
// The window adds its own facts with Register (WindowMethods:
// src/roost/window_methods.hpp), window.get among them. The events under the
// root `window.` are the window's, local to it: BusService::Emit says them,
// roostd never hears of a subscription to them, and bus.publish of such a name
// is InvalidParams.
//
// The methods that have a cache go through its service: sessions.list always
// asks roostd and refreshes the rows, store.get answers from the documents
// that are warm, store.set and store.patch leave the cache to the event that
// follows them, and keymap.get answers from the table of the window's own
// platform once it is loaded; a `platform` of the other platform is asked of
// roostd, not cached, and any other name is InvalidParams. keymap.setCommand
// and keymap.resetCommand go to roostd; the table follows by keymap.changed.
//
// Use it from the GUI thread.
class Dispatcher : public QObject {
    Q_OBJECT

public:
    Dispatcher(BusService& bus, CommandService& commands, KeymapService& keymap,
               PluginService& plugins, SessionService& sessions,
               StoreService& store, QObject* parent = nullptr);

    // As rpc::Dispatcher::Register: false if the method is taken, or the name
    // is reserved by JSON-RPC (starts with "rpc.").
    [[nodiscard]] bool Register(const QString& method, rpc::Handler handler);

    // Removes a method that Register added, for an owner that goes before the
    // Dispatcher: the calls that follow are MethodNotFound. False if there is
    // no such method.
    bool Unregister(const QString& method);

    // The names of the methods, sorted.
    QStringList Methods() const;

    // Whether the answer to `method` depends on the plugin that calls
    // (keymap.setCommand, keymap.resetCommand): only for these the caller
    // looks for the plugin, which is a walk of the JS stack.
    static bool JudgesPlugin(const QString& method);

    // The future finishes in the thread of `context` (this object's, if
    // null), and finishes canceled if the context is destroyed first. An
    // unknown name is MethodNotFound; errors of roostd, whatever their code,
    // pass unchanged. Null params are no params. `plugin` is the id of the
    // plugin whose code calls, empty for the window: what a plugin may ask is
    // narrower for some methods (keymap.setCommand, keymap.resetCommand).
    QFuture<rpc::Result> Call(const QString& method, const QJsonValue& params,
                              QObject* context, const QString& plugin = {});

    // BusService::Subscribe and BusService::Unsubscribe.
    std::expected<BusService::LocalId, rpc::Error> Subscribe(
        const QString& pattern, const QObject* context,
        BusService::Listener listener);
    void Unsubscribe(BusService::LocalId id);

private:
    void RegisterBuiltins(CommandService& commands, KeymapService& keymap,
                          PluginService& plugins, SessionService& sessions,
                          StoreService& store);

    BusService& Bus_;
    std::map<QString, rpc::Handler> Handlers_;
};

}  // namespace roost::api
