#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/desktop_notifier_macos.hpp"

namespace roost::notifications {

std::unique_ptr<DesktopNotifier> MakeDesktopNotifier() {
    return std::make_unique<MacDesktopNotifier>();
}

}  // namespace roost::notifications
