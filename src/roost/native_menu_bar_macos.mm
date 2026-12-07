#include "roost/native_menu_bar.hpp"

#import <AppKit/AppKit.h>

namespace roost::native_menu {

void HideFullScreenItem() {
    // The volatile domain of the registration: this run only, nothing is
    // written to the defaults of the user.
    [[NSUserDefaults standardUserDefaults] registerDefaults:@{
        @"NSFullScreenMenuItemEverywhere" : @NO
    }];
}

void AdoptWindowsMenu(const QString& title) {
    NSMenuItem* item = [NSApp.mainMenu itemWithTitle:title.toNSString()];
    NSMenu* menu = item.submenu;
    if (menu == nil || NSApp.windowsMenu == menu) {
        return;
    }
    // Qt has its own hidden menu there (QCocoaMenuBar::insertWindowMenu);
    // AppKit moves the list of the windows to the new one.
    NSApp.windowsMenu = menu;
}

void BringAllToFront() { [NSApp arrangeInFront:nil]; }

void Minimize() { [NSApp.keyWindow performMiniaturize:nil]; }

void Zoom() { [NSApp.keyWindow performZoom:nil]; }

}  // namespace roost::native_menu
