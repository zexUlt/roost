// A key-down of AppKit, made as the keyboard makes it, and the decision of
// MenuKeyFilter on it (native_menu::HoldsKeyDown): whether the press goes to
// the key window before AppKit looks for a menu item with the key; and the
// key equivalents of the items of AppKit's menus after the filter's
// native_menu::KeepKeyEquivalents. macOS only; an NSEvent and NSMenus are
// made, no window and no window server are needed.

#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "api/keymap_service.hpp"

namespace roost::testing {

// What AppKit puts in a key-down: the virtual key code (kVK_*), the
// characters typed with the modifiers, the ones without them (Shift kept), and
// the modifiers in Qt's names on macOS: Control is the Command key, Meta the
// Control key, Alt the Option key.
struct KeyDown {
    quint16 KeyCode = 0;
    QString Characters;
    QString Ignoring;
    Qt::KeyboardModifiers Modifiers;
};

// Whether MenuKeyFilter hands the key-down to the key window, with `keymap`
// as the window's table.
bool HeldByTheMenuKeyFilter(const KeyDown& key,
                            const api::KeymapService& keymap);

// After native_menu::KeepKeyEquivalents, the titles of the items whose key
// equivalent AppKit may localize (allowsAutomaticKeyEquivalentLocalization)
// among: "new", in no menu; "item", put in a menu; "inner", turned on in a
// submenu that is then given to an item put in a menu (as Qt moves its
// application menu to the bar of a window).
QStringList ItemsThatLocalizeKeyEquivalents();

}  // namespace roost::testing
