#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>

#include <cstddef>
#include <map>
#include <memory>

// Needed while the SDK is 0.x (roost_add_plugin defines it for the module).
#ifndef ROOST_SDK_UNSTABLE_API
#define ROOST_SDK_UNSTABLE_API
#endif
#include <roost/plugin.hpp>

#include "notifications/window/desktop_notifier.hpp"

namespace roost::notifications {

// The desktop notifications of the window (docs/design/05-plugins.md): the
// window's side of the notifications plugin, a controller of its native
// library over roost::sdk::Host, that is, over the public API only. It shows
// what the backend of the plugin asks for on the bus, `notifications.show`
// {title, body, agent?, session?}, if it is the window that was focused last; a
// click on the notification raises the window and opens the session.
//
// What it asks of the window: `window.get` and the event `window.changed`
// {focused, connected} for the focus and the connection, `window.shownSessions`
// for the sessions the terminals of the window show, `window.raise
// {activationToken?}` for the click (src/roost/window_methods.hpp).
//
// Which window: each roost window is a process of its own and knows nothing
// of the others but the bus. When the window gets the keyboard focus it
// publishes `shell.windowFocused` {window}, `window` being the id the owner
// gives this controller (the library makes one for the process); every window
// remembers the last `window` it heard of in that event, its own included,
// since roostd gives all the windows the events in one order. A window shows a
// notification only if the last one it heard of is its own. A window that has
// heard of none shows nothing: with no window ever focused there is none to
// choose, and a window that is only started and not focused is not where the
// user looks. Nothing is published when a window closes; the others go on with
// the last id they have, so a notification asked for after the last focused
// window has gone is shown by nobody.
//
// "Focus" is that of window.changed: the keyboard focus is in the main window
// itself; the focus in the settings window or the about window does not count.
//
// Not shown either: a notification of the session that a terminal panel of the
// window shows, when the window has the focus (the user sees it already). Every
// notification that this window would show is asked of window.shownSessions,
// and decided in the answer with the focus that holds then, so that one path
// keeps the order of the notifications. Any other case is shown as above, the
// window being out of focus or the session another.
//
// A click: `window.raise` with the activation token of the click, and, if the
// notification names a session, the command `sessions.open` {agent, id} (the
// sessions panel handles it, and selects the session as Enter in its list
// does). A notification without one (the test of the plugin) only raises.
//
// When the connection to roostd is lost the last window heard of is forgotten
// (events were missed), and a window that is focused, or was the last focused
// when the connection was lost, says so again when the connection is back.
//
// Threads: the GUI thread only, as the Host. Every callback of the Host
// (subscriptions, answers) runs there. The notifier's Activated is connected
// with the automatic connection, so a click that a notifier emits in another
// thread is queued to the GUI thread (this object's) and never calls the Host
// from the thread of the notifier, where it would be refused; a click that is
// queued when this object is destroyed is dropped by Qt.
//
// Reload: the plugin may be unloaded and loaded again in the same process; the
// last focused window and the "was last when the connection was lost" flag are
// the owner's FocusMemory, so the new controller has them from the old one.
//
// Lifetime: the answers of calls capture a QPointer to this object, so that one
// that is delivered after it is destroyed (the host is still open) does
// nothing. The host and the notifier must outlive it.
// What a window remembers of the choice of the window that shows, apart from
// the controller: the owner keeps it for as long as the process lives (the
// library of the plugin, in static storage), so that a controller made anew
// when the plugin is loaded again goes on from where the old one was. Were it
// empty, the window that was the last focused would not be so for itself while
// the others still take it for the last one, and nobody would show anything
// until it is focused again.
struct FocusMemory {
    // The last window that said it was focused; empty before any did.
    QString LastFocused;
    // This window was the last focused when the connection was lost: it says
    // so again when the connection is back, though it has no focus now.
    bool WasLast = false;
};

class WindowNotifications : public QObject {
    Q_OBJECT

public:
    // `memory` outlives the controller; the controller reads and writes it.
    WindowNotifications(sdk::Host& host, DesktopNotifier& notifier,
                        QString windowId, FocusMemory& memory,
                        QObject* parent = nullptr);
    // With a memory of its own: a controller that is made once.
    WindowNotifications(sdk::Host& host, DesktopNotifier& notifier,
                        QString windowId, QObject* parent = nullptr);

    // The id of this window in shell.windowFocused.
    const QString& WindowId() const { return WindowId_; }

    // The last window that said it was focused; empty before any did.
    const QString& LastFocusedWindow() const { return Memory_.LastFocused; }

    // Whether this window shows the next notification.
    bool IsLastFocused() const { return Memory_.LastFocused == WindowId_; }

private:
    // The subscriptions and the first question, for both constructors.
    void Start();

    struct Target {
        QString Agent;
        QString Session;
    };

    // The state of the window, from window.get or window.changed.
    void OnWindowState(bool focused, bool connected);
    void PublishFocus();
    void OnShow(const QJsonValue& payload);
    // The answer of window.shownSessions for the notification `shown`.
    void Decide(const QJsonObject& shown, const sdk::Reply& answer);
    void OnActivated(const QString& id, const QString& activationToken);
    void OpenSession(const Target& target);

    sdk::Host& Host_;
    DesktopNotifier& Notifier_;
    QString WindowId_;
    std::unique_ptr<FocusMemory> OwnMemory_;
    FocusMemory& Memory_;
    bool Focused_ = false;
    bool Connected_ = false;
    // window.changed has said the state: the answer of window.get, which was
    // asked before and is older, is dropped.
    bool StateKnown_ = false;
    quint64 NextId_ = 1;
    // What a click on a notification that names a session opens, by the id
    // given to the notifier; the oldest go first once there are too many.
    std::map<quint64, Target> Targets_;
    // Last: they go first, so that no event arrives at a half-destroyed object.
    sdk::Subscription Shown_;
    sdk::Subscription Focus_;
    sdk::Subscription Changed_;
};

}  // namespace roost::notifications
