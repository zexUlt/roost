#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/desktop_notifier_linux.hpp"

namespace roost::notifications {

std::unique_ptr<DesktopNotifier> MakeDesktopNotifier() {
    return std::make_unique<LinuxDesktopNotifier>();
}

}  // namespace roost::notifications
