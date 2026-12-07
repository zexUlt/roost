#include "helpers/key_down_macos.hpp"

#import <AppKit/AppKit.h>

#include "roost/native_menu_bar.hpp"

namespace roost::testing {

bool HeldByTheMenuKeyFilter(const KeyDown& key, const api::KeymapService& keymap) {
    NSEventModifierFlags flags = 0;
    if (key.Modifiers.testFlag(Qt::ShiftModifier)) {
        flags |= NSEventModifierFlagShift;
    }
    if (key.Modifiers.testFlag(Qt::ControlModifier)) {
        flags |= NSEventModifierFlagCommand;
    }
    if (key.Modifiers.testFlag(Qt::MetaModifier)) {
        flags |= NSEventModifierFlagControl;
    }
    if (key.Modifiers.testFlag(Qt::AltModifier)) {
        flags |= NSEventModifierFlagOption;
    }
    NSEvent* const event = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                            location:NSZeroPoint
                                       modifierFlags:flags
                                           timestamp:0
                                        windowNumber:0
                                             context:nil
                                          characters:key.Characters.toNSString()
                         charactersIgnoringModifiers:key.Ignoring.toNSString()
                                           isARepeat:NO
                                             keyCode:key.KeyCode];
    return event != nil && native_menu::HoldsKeyDown(event, keymap);
}

QStringList ItemsThatLocalizeKeyEquivalents() {
    native_menu::KeepKeyEquivalents();
    NSMenuItem* const fresh = [[NSMenuItem alloc] initWithTitle:@"new"
                                                         action:nil
                                                  keyEquivalent:@"z"];
    NSMenu* const menu = [[NSMenu alloc] initWithTitle:@"menu"];
    NSMenuItem* const item = [[NSMenuItem alloc] initWithTitle:@"item"
                                                        action:nil
                                                 keyEquivalent:@"z"];
    [menu addItem:item];
    NSMenu* const submenu = [[NSMenu alloc] initWithTitle:@"submenu"];
    NSMenuItem* const inner = [[NSMenuItem alloc] initWithTitle:@"inner"
                                                         action:nil
                                                  keyEquivalent:@"y"];
    [submenu addItem:inner];
    // As an item of a menu made before the filter was installed.
    inner.allowsAutomaticKeyEquivalentLocalization = YES;
    NSMenuItem* const parent = [[NSMenuItem alloc] initWithTitle:@"parent"
                                                          action:nil
                                                   keyEquivalent:@""];
    parent.submenu = submenu;
    [menu insertItem:parent atIndex:0];
    QStringList titles;
    for (NSMenuItem* const each : @[ fresh, item, inner ]) {
        if (each.allowsAutomaticKeyEquivalentLocalization) {
            titles.append(QString::fromNSString(each.title));
        }
    }
    return titles;
}

}  // namespace roost::testing
