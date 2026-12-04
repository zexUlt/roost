#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/desktop_notifier_macos.hpp"

#include <utility>

namespace roost::notifications {

std::unique_ptr<DesktopNotifier> MakeDesktopNotifier(NotifierLog log) {
    return std::make_unique<MacDesktopNotifier>(std::move(log));
}

}  // namespace roost::notifications
