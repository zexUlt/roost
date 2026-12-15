#pragma once

#include <QJsonArray>
#include <QString>

#include "core/key_chord.hpp"

namespace roost {

// The key of the table as the menu bar shows it in its key column: the text
// of the sequence that Qt makes the key equivalent of the native item from
// (QCocoaMenuItem::mergeAccel reads the text after a tab as NativeText), with
// the glyphs of macOS there ("⇧⌘D"). Qt's Control is Command on macOS and
// its Meta the Control key. "" for a key Qt has no key for, and on macOS for
// Delete (the forward delete): Qt gives its item the delete character
// (QCocoaMenuItem::sync), which AppKit matches with the Backspace key, so the
// item would run on another key than the table's. The palette and the page
// Keys show it; the menus of Linux, drawn by Qt, show it too.
QString MenuKeyOf(const KeyChord& chord, EPlatform platform);

// The key of the key column for a command: of the keys `bindings` (the
// "bindings" of the keymap table) has for it that MenuKeyOf can show, the
// first one without a panel type (`when`), else the first one. "" for none.
QString MenuKeyOfCommand(const QJsonArray& bindings, const QString& command,
                         EPlatform platform);

}  // namespace roost
