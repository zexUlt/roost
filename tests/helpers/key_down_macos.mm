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

}  // namespace roost::testing
