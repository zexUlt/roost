// The keyboard layout of macOS: Text Input Sources (HIToolbox).

#include "terminal/keyboard_layout.hpp"

#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>

#include <array>
#include <cstddef>

namespace roost {

namespace {

// The US letter keys A to Z (kVK_ANSI_*, HIToolbox/Events.h).
constexpr std::array<UInt16, 26> LETTER_KEYS = {
    kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F,
    kVK_ANSI_G, kVK_ANSI_H, kVK_ANSI_I, kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L,
    kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R,
    kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X,
    kVK_ANSI_Y, kVK_ANSI_Z,
};

// The character a key types with no modifier, 0 for none or a dead key.
char32_t Typed(const UCKeyboardLayout* layout, UInt16 key) {
    UInt32 deadKeyState = 0;
    std::array<UniChar, 4> chars{};
    UniCharCount length = 0;
    const OSStatus status = UCKeyTranslate(
        layout, key, kUCKeyActionDown, 0, LMGetKbdType(),
        kUCKeyTranslateNoDeadKeysMask, &deadKeyState, chars.size(), &length,
        chars.data());
    if (status != noErr || length == 0) {
        return 0;
    }
    if (CFStringIsSurrogateHighCharacter(chars[0]) && length > 1) {
        return CFStringGetLongCharacterForSurrogatePair(chars[0], chars[1]);
    }
    return chars[0];
}

}  // namespace

ELayoutScript QueryOsLayout() {
    // The layout itself, not the input source: an input method (Pinyin, Kana)
    // types its keys through a layout, and that is what Qt's key events carry.
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (source == nullptr) {
        return ELayoutScript::Unknown;
    }
    ELayoutScript script = ELayoutScript::Unknown;
    const auto data = static_cast<CFDataRef>(
        TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
    if (data != nullptr) {
        const auto* layout =
            reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(data));
        std::array<char32_t, LETTER_KEYS.size()> typed{};
        for (std::size_t i = 0; i < LETTER_KEYS.size(); ++i) {
            typed[i] = Typed(layout, LETTER_KEYS[i]);
        }
        script = ScriptOfLetters(typed);
    }
    CFRelease(source);
    return script;
}

struct OsLayoutWatch::Impl {
    id Observer = nil;
    QMetaObject::Connection Activation;
};

OsLayoutWatch::OsLayoutWatch() : Impl_(std::make_unique<Impl>()) {
    SetOsLayout(QueryOsLayout());
    // While the application is not active the center holds the notifications
    // and gives the last one after it is active again, when a key may already
    // have come: the activation asks the OS itself, before any key press.
    if (auto* const gui =
            qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        Impl_->Activation = QObject::connect(
            gui, &QGuiApplication::applicationStateChanged,
            [](Qt::ApplicationState state) {
                if (state == Qt::ApplicationActive) {
                    SetOsLayout(QueryOsLayout());
                }
            });
    }
    // On the main queue, which the GUI thread's run loop serves.
    Impl_->Observer = [[NSDistributedNotificationCenter defaultCenter]
        addObserverForName:(__bridge NSString*)kTISNotifySelectedKeyboardInputSourceChanged
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* notification) {
                  (void)notification;
                  SetOsLayout(QueryOsLayout());
                }];
}

OsLayoutWatch::~OsLayoutWatch() {
    if (Impl_->Observer != nil) {
        [[NSDistributedNotificationCenter defaultCenter] removeObserver:Impl_->Observer];
    }
    QObject::disconnect(Impl_->Activation);
    SetOsLayout(ELayoutScript::Unknown);
}

}  // namespace roost
