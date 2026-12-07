// A key-down of AppKit, made as the keyboard makes it, and the decision of
// MenuKeyFilter on it (native_menu::HoldsKeyDown): whether the press goes to
// the key window before AppKit looks for a menu item with the key. macOS only;
// an NSEvent is made, no window and no window server are needed.

#pragma once

#include <QString>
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

}  // namespace roost::testing
