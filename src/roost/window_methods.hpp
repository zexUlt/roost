#pragma once

#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QQuickWindow>
#include <QString>

#include <functional>

#include "api/api.hpp"
#include "core/rpc.hpp"

namespace roost {

// Runs `fn` with the environment variable XDG_ACTIVATION_TOKEN set to `token`,
// and puts back what it was (unset, if it was unset) afterwards: on Wayland Qt
// takes the token of the next requestActivate() from it. An empty token leaves
// the environment alone. GUI thread only.
void WithActivationToken(const QString& token, const std::function<void()>& fn);

// The facts of the main window that a native plugin needs and the dispatcher
// does not have (design.md §5, "Один API"), for QML and the SDK
// host alike:
//   window.get             -> {focused, connected}
//   window.shownSessions   -> {sessions: [{agent, id}]}
//   window.raise           {activationToken?} -> null
// and the event `window.changed` {focused, connected}, which is local to the
// window (BusService::Emit; roostd never hears of it).
//
// focused: the keyboard focus is in the main window itself, not in a window
// of the settings, the about dialog or a child window of it. connected: the
// connection to roostd is up (Api::IsConnected). `window.changed` is said when
// either changes; a connection that comes back is said after the listeners of
// the bus are subscribed again, as Api::Connected is.
//
// shownSessions: the sessions of the visible terminals and of the visible
// chats (chat.view with its feed) of the window, in the order of the item tree,
// each once. A terminal or chat that is not visible, or whose parent is not,
// shows nothing; nor does any while the window itself is hidden or minimized. A
// window that another one covers, or that is on another desktop, still shows
// its sessions: Qt does not say that.
//
// raise: raise() and requestActivate() on the main window. A non-empty
// `activationToken` is XDG_ACTIVATION_TOKEN for that requestActivate only
// (WithActivationToken); one that is not a string is InvalidParams.
//
// The methods are taken out of the dispatcher when the object is destroyed:
// after that the calls are MethodNotFound, and the object may go before or
// after the engine of the plugins. GUI thread only. The api must outlive it.
class WindowMethods : public QObject {
    Q_OBJECT

public:
    // What requestActivate() of raise does; a seam of the tests, which watch
    // the environment inside the call.
    using Activator = std::function<void(QQuickWindow&)>;

    WindowMethods(api::Api& api, QQuickWindow& main, Activator activate = {},
                  QObject* parent = nullptr);
    ~WindowMethods() override;

private:
    struct State {
        bool Focused = false;
        bool Connected = false;
        bool operator==(const State&) const = default;
    };

    State Current() const;
    // Says window.changed if the state is not the one said last. A change that
    // comes while a listener of window.changed runs is said after it returns.
    void Refresh();
    QJsonValue Get() const;
    QJsonValue ShownSessions() const;
    rpc::Result Raise(const QJsonValue& params);

    api::Api& Api_;
    QPointer<QQuickWindow> Main_;
    Activator Activate_;
    QStringList Registered_;
    State Said_;
    bool Saying_ = false;
};

}  // namespace roost
