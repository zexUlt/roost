#include "roost/native_menu_bar.hpp"

// A platform without a native menu bar: the window has none there.
namespace roost::native_menu {

void HideFullScreenItem() {}

void KeepKeyEquivalents() {}

void KeepAccessibleTitles() {}

void AdoptWindowsMenu(const QString& /*title*/) {}

void BringAllToFront() {}

void Minimize() {}

void Zoom() {}

void SetSettingsKey(const QString& /*column*/) {}

bool FilterKeyDown(void* /*message*/, const api::KeymapService& /*keymap*/) {
    return false;
}

}  // namespace roost::native_menu
