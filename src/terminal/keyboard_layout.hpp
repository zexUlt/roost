#pragma once

#include <memory>

#include "terminal/physical_keys.hpp"

namespace roost {

// The current keyboard layout as the OS reports it, judged by
// ScriptOfLetters from what its US letter keys type. One file per platform:
// - macOS (keyboard_layout_macos.mm): the Text Input Sources of HIToolbox,
//   the Unicode key layout data of TISCopyCurrentKeyboardLayoutInputSource
//   (the layout an input method types with, too) through UCKeyTranslate;
//   the distributed notification
//   kTISNotifySelectedKeyboardInputSourceChanged tells a switch, and the
//   activation of the application asks again.
// - Linux on xcb (keyboard_layout_linux.cpp): the keymap of the core keyboard
//   through xkbcommon-x11, each group judged once, and the effective group of
//   the XKB StateNotify events that Qt's connection selects; MapNotify and
//   NewKeyboardNotify load the keymap again.
// - Linux on Wayland and offscreen, other platforms: Unknown. Qt's Wayland
//   plugin exposes the wl_keyboard it listens to (QWaylandApplication), not
//   its keymap or group, so NonLatinLayout falls back to the letters there.

// Asks the OS now. Needs a QGuiApplication on Linux; on macOS the GUI thread.
ELayoutScript QueryOsLayout();

// Keeps SetOsLayout up to date while it lives: sets it when constructed and at
// every switch the OS reports, and back to Unknown when destroyed. One for the
// process, on the GUI thread, after the QGuiApplication.
class OsLayoutWatch {
public:
    OsLayoutWatch();
    ~OsLayoutWatch();
    OsLayoutWatch(const OsLayoutWatch&) = delete;
    OsLayoutWatch& operator=(const OsLayoutWatch&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl_;
};

}  // namespace roost
