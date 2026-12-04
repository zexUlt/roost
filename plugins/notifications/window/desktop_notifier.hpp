#pragma once

#include <QObject>
#include <QString>
#include <QtLogging>

#include <functional>
#include <memory>

namespace roost::notifications {

// What the window needs of the operating system to show a notification: the
// seam between WindowNotifications, which decides whether and what to show,
// and the platform, which draws it. One implementation per platform is built
// (CMake picks MakeDesktopNotifier's file): D-Bus on Linux, UserNotifications
// on macOS, nothing elsewhere. Tests install their own through the same
// interface.
//
// GUI thread only: Show is called there and Activated is emitted there (an
// implementation whose system calls back on another thread hands the click to
// the GUI thread before it emits). `id` is the window's own name of a
// notification: the implementation gives it back in Activated and does not
// interpret it.
class DesktopNotifier : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // Shows a notification. When the system cannot show it, the implementation
    // warns (once, not for each notification) and shows nothing.
    virtual void Show(const QString& id, const QString& title,
                      const QString& body) = 0;

signals:
    // The user clicked the notification `id` (its default action).
    // `activationToken` is the token the system gave that click for asking the
    // window manager for the focus (the XDG activation token on Wayland); empty
    // when there is none. It is only passed on: the implementation does not
    // touch the environment.
    void Activated(const QString& id, const QString& activationToken);
};

// Where a notifier says that it cannot show: one line, a warning. The plugin
// gives the log of its host (the plugin's own category, as for a third-party
// plugin); a notifier made without one writes to Qt's log.
using NotifierLog = std::function<void(const QString& warning)>;

inline void WarnToQt(const QString& warning) {
    qWarning("roost: %s", qUtf8Printable(warning));
}

// The notifier of this platform.
std::unique_ptr<DesktopNotifier> MakeDesktopNotifier(NotifierLog log);

}  // namespace roost::notifications
