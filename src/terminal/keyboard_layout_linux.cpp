// The keyboard layout of Linux: XKB of the X server on Qt's xcb connection,
// read through xkbcommon-x11. Wayland and offscreen do not tell.

#include "terminal/keyboard_layout.hpp"

#include <QtGui/qtguiglobal.h>

#if QT_CONFIG(xcb)

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QCoreApplication>
#include <QGuiApplication>

#include <xcb/xcb.h>
// xcb/xkb.h names a member `explicit`, a keyword of C++: renamed while it is
// read, as Qt's xcb plugin does (qxcbkeyboard.h). Clang warns of a macro
// named as a keyword (-Wkeyword-macro): silenced for these lines only.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
// NOLINTNEXTLINE(readability-identifier-naming)
#define explicit dont_use_cxx_explicit
#include <xcb/xkb.h>
#undef explicit
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include <xkbcommon/xkbcommon-x11.h>
#include <xkbcommon/xkbcommon.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace roost {

namespace {

// The xkb keycodes of the US letter keys A to Z (KEY_* of
// linux/input-event-codes.h plus 8), as in physical_keys.cpp.
constexpr std::array<xkb_keycode_t, 26> LETTER_KEYCODES = {
    38, 56, 54, 40, 26, 41, 42, 43, 31, 44, 45, 46, 58,
    57, 32, 33, 24, 27, 39, 28, 30, 55, 25, 53, 29, 52,
};

struct ContextUnref {
    void operator()(xkb_context* context) const { xkb_context_unref(context); }
};
struct KeymapUnref {
    void operator()(xkb_keymap* keymap) const { xkb_keymap_unref(keymap); }
};
struct StateUnref {
    void operator()(xkb_state* state) const { xkb_state_unref(state); }
};

// The core keyboard on the connection of Qt's xcb plugin, XKB set up on it.
struct XkbDevice {
    xcb_connection_t* Connection = nullptr;
    std::int32_t Id = -1;
    // The type of the first XKB event: all XKB events have it, xkbType tells
    // which one.
    std::uint8_t FirstEvent = 0;
};

// nullopt on another platform than xcb, or with no XKB on the server.
std::optional<XkbDevice> CoreKeyboard() {
    auto* const gui =
        qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    auto* const x11 =
        gui != nullptr
            ? gui->nativeInterface<QNativeInterface::QX11Application>()
            : nullptr;
    if (x11 == nullptr || x11->connection() == nullptr) {
        return std::nullopt;
    }
    XkbDevice device;
    device.Connection = x11->connection();
    if (xkb_x11_setup_xkb_extension(
            device.Connection, XKB_X11_MIN_MAJOR_XKB_VERSION,
            XKB_X11_MIN_MINOR_XKB_VERSION, XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS,
            nullptr, nullptr, &device.FirstEvent, nullptr) == 0) {
        return std::nullopt;
    }
    device.Id = xkb_x11_get_core_keyboard_device_id(device.Connection);
    if (device.Id == -1) {
        return std::nullopt;
    }
    return device;
}

// The script of each group of the keymap, and the effective group.
struct Keyboard {
    std::vector<ELayoutScript> Groups;
    xkb_layout_index_t Group = 0;
};

std::optional<Keyboard> LoadKeyboard(const XkbDevice& device) {
    const std::unique_ptr<xkb_context, ContextUnref> context(
        xkb_context_new(XKB_CONTEXT_NO_FLAGS));
    if (context == nullptr) {
        return std::nullopt;
    }
    const std::unique_ptr<xkb_keymap, KeymapUnref> keymap(
        xkb_x11_keymap_new_from_device(context.get(), device.Connection,
                                       device.Id, XKB_KEYMAP_COMPILE_NO_FLAGS));
    if (keymap == nullptr) {
        return std::nullopt;
    }
    const std::unique_ptr<xkb_state, StateUnref> state(
        xkb_x11_state_new_from_device(keymap.get(), device.Connection,
                                      device.Id));
    if (state == nullptr) {
        return std::nullopt;
    }
    Keyboard keyboard;
    const xkb_layout_index_t groups = xkb_keymap_num_layouts(keymap.get());
    for (xkb_layout_index_t group = 0; group < groups; ++group) {
        std::array<char32_t, LETTER_KEYCODES.size()> typed{};
        for (std::size_t i = 0; i < LETTER_KEYCODES.size(); ++i) {
            const xkb_keysym_t* syms = nullptr;
            const int count = xkb_keymap_key_get_syms_by_level(
                keymap.get(), LETTER_KEYCODES[i], group, 0, &syms);
            typed[i] = count > 0 ? xkb_keysym_to_utf32(syms[0]) : 0;
        }
        keyboard.Groups.push_back(ScriptOfLetters(typed));
    }
    keyboard.Group =
        xkb_state_serialize_layout(state.get(), XKB_STATE_LAYOUT_EFFECTIVE);
    return keyboard;
}

ELayoutScript ScriptOf(const std::optional<Keyboard>& keyboard) {
    if (!keyboard || keyboard->Group >= keyboard->Groups.size()) {
        return ELayoutScript::Unknown;
    }
    return keyboard->Groups[keyboard->Group];
}

}  // namespace

ELayoutScript QueryOsLayout() {
    const std::optional<XkbDevice> device = CoreKeyboard();
    return device ? ScriptOf(LoadKeyboard(*device)) : ELayoutScript::Unknown;
}

// Qt's xcb plugin selects the XKB StateNotify, MapNotify and NewKeyboardNotify
// events of the core keyboard on its connection and passes every event to the
// native event filters first. A StateNotify carries the effective group; the
// other two come when the keymap changes (setxkbmap; some desktops make a new
// keymap at every switch).
struct OsLayoutWatch::Impl final : QAbstractNativeEventFilter {
    std::optional<XkbDevice> Device;
    std::optional<Keyboard> Keys;

    bool nativeEventFilter(const QByteArray& eventType, void* message,
                           qintptr* /*result*/) override {
        if (!Device || eventType != "xcb_generic_event_t") {
            return false;
        }
        const auto* const event =
            static_cast<const xcb_generic_event_t*>(message);
        if ((event->response_type & 0x7F) != Device->FirstEvent) {
            return false;
        }
        // Every XKB event has xkbType and deviceID where StateNotify has them.
        const auto* const notify =
            static_cast<const xcb_xkb_state_notify_event_t*>(message);
        if (static_cast<std::int32_t>(notify->deviceID) != Device->Id) {
            return false;
        }
        switch (notify->xkbType) {
            case XCB_XKB_STATE_NOTIFY:
                if (Keys) {
                    Keys->Group = notify->group;
                }
                break;
            case XCB_XKB_MAP_NOTIFY:
                Keys = LoadKeyboard(*Device);
                break;
            case XCB_XKB_NEW_KEYBOARD_NOTIFY:
                // As Qt does: only new keycodes change the keymap.
                if ((static_cast<const xcb_xkb_new_keyboard_notify_event_t*>(
                         message)
                         ->changed &
                     XCB_XKB_NKN_DETAIL_KEYCODES) == 0) {
                    return false;
                }
                Keys = LoadKeyboard(*Device);
                break;
            default:
                return false;
        }
        SetOsLayout(ScriptOf(Keys));
        return false;
    }
};

OsLayoutWatch::OsLayoutWatch() : Impl_(std::make_unique<Impl>()) {
    Impl_->Device = CoreKeyboard();
    if (Impl_->Device) {
        Impl_->Keys = LoadKeyboard(*Impl_->Device);
        QCoreApplication::instance()->installNativeEventFilter(Impl_.get());
    }
    SetOsLayout(ScriptOf(Impl_->Keys));
}

OsLayoutWatch::~OsLayoutWatch() {
    if (Impl_->Device) {
        if (QCoreApplication* const app = QCoreApplication::instance()) {
            app->removeNativeEventFilter(Impl_.get());
        }
    }
    SetOsLayout(ELayoutScript::Unknown);
}

}  // namespace roost

#else  // QT_CONFIG(xcb)

// A Qt with no xcb plugin: the letters judge the layout.

namespace roost {

ELayoutScript QueryOsLayout() { return ELayoutScript::Unknown; }

struct OsLayoutWatch::Impl {};

OsLayoutWatch::OsLayoutWatch() { SetOsLayout(ELayoutScript::Unknown); }

OsLayoutWatch::~OsLayoutWatch() { SetOsLayout(ELayoutScript::Unknown); }

}  // namespace roost

#endif  // QT_CONFIG(xcb)
