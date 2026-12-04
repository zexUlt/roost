#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/desktop_notifier_linux.hpp"

#include <utility>

namespace roost::notifications {

std::unique_ptr<DesktopNotifier> MakeDesktopNotifier(NotifierLog log) {
    return std::make_unique<LinuxDesktopNotifier>(
        &LinuxDesktopNotifier::SessionBus, std::move(log));
}

}  // namespace roost::notifications
