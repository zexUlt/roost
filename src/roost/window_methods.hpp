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
// and unsets it afterwards: on Wayland Qt takes the token of the next
// requestActivate() from it. An empty token leaves the environment alone.
void WithActivationToken(const QString& token, const std::function<void()>& fn);

// The facts of the main window that a native plugin needs and the dispatcher
// does not have (docs/design/05-plugins.md, "Один API"), for QML and the SDK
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
// shownSessions: the sessions of the visible terminals of the window, in the
// order of the item tree, each once. A terminal that is not visible, or whose
// parent is not, shows nothing.
//
// raise: raise() and requestActivate() on the main window. A non-empty
// `activationToken` is XDG_ACTIVATION_TOKEN for that requestActivate only
// (WithActivationToken); one that is not a string is InvalidParams.
//
// The methods stay in the dispatcher: use the object for as long as the Api
// can be called. GUI thread only. The api and the window must outlive it.
class WindowMethods : public QObject {
    Q_OBJECT

public:
    WindowMethods(api::Api& api, QQuickWindow& main, QObject* parent = nullptr);

private:
    struct State {
        bool Focused = false;
        bool Connected = false;
        bool operator==(const State&) const = default;
    };

    State Current() const;
    // Says window.changed if the state is not the one said last.
    void Refresh();
    QJsonValue Get() const;
    QJsonValue ShownSessions() const;
    rpc::Result Raise(const QJsonValue& params);

    api::Api& Api_;
    QPointer<QQuickWindow> Main_;
    State Said_;
};

}  // namespace roost
