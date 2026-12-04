// The native library of the notifications plugin, loaded by the window before
// the QML of the plugin (design.md §5, "Нативные плагины"): the
// window's side of the desktop notifications. The window shows what the
// backend of the plugin publishes as `notifications.show` (WindowNotifications)
// through the notifier of the platform (DesktopNotifier). Nothing of it is in
// the core: the library talks to the window over the SDK and the API only.
// ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION come from roost_add_plugin
// (CMakeLists.txt).
#include <QString>
#include <QUuid>

#include <roost/plugin.hpp>

#include <memory>

#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/window_notifications.hpp"

namespace roost {

namespace {

using roost::notifications::DesktopNotifier;
using roost::notifications::FocusMemory;
using roost::notifications::WindowNotifications;

// The id of this window in shell.windowFocused: made once for the process, not
// for each init, so that a plugin that is unloaded and loaded again is the same
// window to the others (the library is never unloaded, so this one stays).
const QString& WindowId() {
    static const QString WINDOW_ID =
        QUuid::createUuid().toString(QUuid::WithoutBraces);
    return WINDOW_ID;
}

// The choice of the window that shows, kept as the id is: a controller made by
// the next init goes on from the last focused window the old one knew, as the
// other windows still count on it (see FocusMemory).
FocusMemory& Memory() {
    static FocusMemory memory;
    return memory;
}

// What init makes and shutdown deletes: the controller goes before the
// notifier it uses (the order of the members: the destructor of the class goes
// from the last to the first). The host is closed before shutdown, so a click
// that reaches the notifier after that finds a controller whose calls are
// refused, or none.
class NotificationsWindow {
public:
    explicit NotificationsWindow(roost::sdk::Host& host)
        : Notifier_(roost::notifications::MakeDesktopNotifier(
              [&host](const QString& warning) {
                  host.Log(roost::sdk::ELogLevel::Warning,
                           warning.toStdString());
              })),
          Controller_(host, *Notifier_, WindowId(), Memory()) {}

private:
    std::unique_ptr<DesktopNotifier> Notifier_;
    WindowNotifications Controller_;
};

}  // namespace

}  // namespace roost

ROOST_PLUGIN_CLASS(roost::NotificationsWindow)
