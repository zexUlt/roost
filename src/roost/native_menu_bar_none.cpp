#include "roost/native_menu_bar.hpp"

// A platform without a native menu bar: the window has none there.
namespace roost::native_menu {

void HideFullScreenItem() {}

void AdoptWindowsMenu(const QString& /*title*/) {}

void BringAllToFront() {}

void Minimize() {}

void Zoom() {}

}  // namespace roost::native_menu
