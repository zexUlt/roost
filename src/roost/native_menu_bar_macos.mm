#include "roost/native_menu_bar.hpp"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QWindow>

#include <algorithm>

#import <AppKit/AppKit.h>

#include "roost/key_matcher.hpp"

namespace roost::native_menu {

namespace {

// The keys whose character AppKit gives in its own form, as Qt reads them
// (QAppleKeyMapper::fromCocoaKey, the table cocoaKeys); the other characters
// are their Qt key in upper case.
int QtKeyOf(QChar character) {
    switch (character.unicode()) {
        case NSEnterCharacter:
            return Qt::Key_Enter;
        case NSBackspaceCharacter:
        case NSDeleteCharacter:
            return Qt::Key_Backspace;
        case NSTabCharacter:
            return Qt::Key_Tab;
        case NSNewlineCharacter:
        case NSCarriageReturnCharacter:
            return Qt::Key_Return;
        case NSBackTabCharacter:
            return Qt::Key_Backtab;
        case 0x1B:
            return Qt::Key_Escape;
        case NSUpArrowFunctionKey:
            return Qt::Key_Up;
        case NSDownArrowFunctionKey:
            return Qt::Key_Down;
        case NSLeftArrowFunctionKey:
            return Qt::Key_Left;
        case NSRightArrowFunctionKey:
            return Qt::Key_Right;
        case NSInsertFunctionKey:
            return Qt::Key_Insert;
        case NSDeleteFunctionKey:
            return Qt::Key_Delete;
        case NSHomeFunctionKey:
            return Qt::Key_Home;
        case NSEndFunctionKey:
            return Qt::Key_End;
        case NSPageUpFunctionKey:
            return Qt::Key_PageUp;
        case NSPageDownFunctionKey:
            return Qt::Key_PageDown;
        default:
            break;
    }
    if (character.unicode() >= NSF1FunctionKey && character.unicode() <= NSF35FunctionKey) {
        return Qt::Key_F1 + (character.unicode() - NSF1FunctionKey);
    }
    return character.toUpper().unicode();
}

// The key press that Qt makes of a key-down (qnsview_keys.mm,
// KeyEvent::KeyEvent, and QAppleKeyMapper::fromCocoaModifiers): with Ctrl or
// Alt the character without the modifiers (Alt+Z is Z, not the Ω it types),
// else the typed one; the native codes of the event, so that ChordOf finds
// the physical key.
QKeyEvent KeyPressOf(NSEvent* event) {
    const NSEventModifierFlags flags = event.modifierFlags;
    Qt::KeyboardModifiers modifiers;
    modifiers.setFlag(Qt::ShiftModifier, (flags & NSEventModifierFlagShift) != 0);
    // Qt's Control is Command on macOS, its Meta the Control key.
    modifiers.setFlag(Qt::ControlModifier, (flags & NSEventModifierFlagCommand) != 0);
    modifiers.setFlag(Qt::MetaModifier, (flags & NSEventModifierFlagControl) != 0);
    modifiers.setFlag(Qt::AltModifier, (flags & NSEventModifierFlagOption) != 0);
    modifiers.setFlag(Qt::KeypadModifier, (flags & NSEventModifierFlagNumericPad) != 0);
    NSString* const ignoring = event.charactersIgnoringModifiers;
    NSString* const characters = event.characters;
    int key = Qt::Key_unknown;
    if (characters.length > 0 || ignoring.length > 0) {
        QChar character = QChar::ReplacementCharacter;
        const bool controlOrOption =
            (flags & (NSEventModifierFlagControl | NSEventModifierFlagOption)) != 0;
        if (controlOrOption && ignoring.length > 0) {
            character = QChar([ignoring characterAtIndex:0]);
        } else if (characters.length > 0) {
            character = QChar([characters characterAtIndex:0]);
        }
        key = QtKeyOf(character);
    }
    return QKeyEvent(QEvent::KeyPress, key, modifiers, 0, event.keyCode,
                     static_cast<quint32>(flags), QString::fromNSString(characters), event.ARepeat);
}

// The item "Settings…" of the application menu: Qt merges the item whose
// text starts with "Setting" into the item of its menu loader, which it
// titles "Preferences..." through its translation (qcocoamenuitem.mm,
// mergeText and qt_mac_applicationmenu_string), "Settings…" with the one of
// UseSettingsTitle.
NSMenuItem* SettingsItem() {
    const char* const source = "Preferences...";
    QString title = QCoreApplication::translate("QMenuBar", source);
    if (title == QLatin1StringView(source)) {
        title = QCoreApplication::translate("MAC_APPLICATION_MENU", source);
    }
    NSMenu* const application = NSApp.mainMenu.itemArray.firstObject.submenu;
    return [application itemWithTitle:title.toNSString()];
}

// The item and the items of its submenu, deep, without AppKit's localization
// of their key equivalents.
void KeepKeyEquivalentsOf(NSMenuItem* item) {
    item.allowsAutomaticKeyEquivalentLocalization = NO;
    for (NSMenuItem* child in item.submenu.itemArray) {
        KeepKeyEquivalentsOf(child);
    }
}

// The item and the items of its submenu, deep, with the title of the item for
// the accessibility API (what VoiceOver reads) without the U+2060 of
// WithoutRole; an item without one keeps AppKit's own (its title).
void KeepAccessibleTitlesOf(NSMenuItem* item) {
    NSString* const title = item.title;
    NSString* const joiner = [NSString stringWithFormat:@"%C", static_cast<unichar>(0x2060)];
    NSString* const spoken = [title stringByReplacingOccurrencesOfString:joiner withString:@""];
    const bool joined = ![spoken isEqualToString:title];
    NSString* const current = item.accessibilityTitle;
    const bool kept = current == nil ? !joined : [current isEqualToString:spoken];
    if (!kept) {
        item.accessibilityTitle = joined ? spoken : nil;
    }
    for (NSMenuItem* child in item.submenu.itemArray) {
        KeepAccessibleTitlesOf(child);
    }
}

// The item that a notification of NSMenu names (NSMenuItemIndex), nil without
// one.
NSMenuItem* ItemOf(NSNotification* notification) {
    NSMenu* const menu = notification.object;
    NSNumber* const index = notification.userInfo[@"NSMenuItemIndex"];
    if (![menu isKindOfClass:[NSMenu class]] || index == nil || index.integerValue < 0 ||
        index.integerValue >= menu.numberOfItems) {
        return nil;
    }
    return [menu itemAtIndex:index.integerValue];
}

// Whether the window is one of Qt's, a popup too: the window of the NSView of
// a QWindow that has its native window.
bool IsQtWindow(NSWindow* window) {
    if (window == nil) {
        return false;
    }
    const QWindowList windows = QGuiApplication::allWindows();
    return std::ranges::any_of(windows, [window](const QWindow* qt) {
        return qt->handle() != nullptr &&
               ((__bridge NSView*)reinterpret_cast<void*>(qt->winId())).window == window;
    });
}

}  // namespace

void KeepKeyEquivalents() {
    // The observer lives as long as the process; once.
    static id<NSObject> observer = nil;
    if (observer != nil) {
        return;
    }
    for (NSMenuItem* item in NSApp.mainMenu.itemArray) {
        KeepKeyEquivalentsOf(item);
    }
    // Any menu (object nil): Qt builds the bar's menus before it makes one of
    // them the main menu, and moves its application menu between them.
    observer = [NSNotificationCenter.defaultCenter
        addObserverForName:NSMenuDidAddItemNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification* notification) {
                  NSMenuItem* const item = ItemOf(notification);
                  if (item != nil) {
                      KeepKeyEquivalentsOf(item);
                  }
                }];
}

void KeepAccessibleTitles() {
    // The observers live as long as the process; once.
    static NSArray<id<NSObject>>* observers = nil;
    if (observers != nil) {
        return;
    }
    for (NSMenuItem* item in NSApp.mainMenu.itemArray) {
        KeepAccessibleTitlesOf(item);
    }
    // Any menu (object nil), as KeepKeyEquivalents. Qt sets the title of an
    // item before it is in a menu and on every sync after
    // (qcocoamenuitem.mm, QCocoaMenuItem::sync), which AppKit announces as a
    // change of the item.
    const auto keep = ^(NSNotification* notification) {
      NSMenuItem* const item = ItemOf(notification);
      if (item != nil) {
          KeepAccessibleTitlesOf(item);
      }
    };
    NSNotificationCenter* const center = NSNotificationCenter.defaultCenter;
    observers = @[
        [center addObserverForName:NSMenuDidAddItemNotification
                            object:nil
                             queue:nil
                        usingBlock:keep],
        [center addObserverForName:NSMenuDidChangeItemNotification
                            object:nil
                             queue:nil
                        usingBlock:keep],
    ];
}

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

void SetSettingsKey(const QString& column) {
    NSMenuItem* const item = SettingsItem();
    if (item == nil) {
        return;
    }
    const std::optional<KeyEquivalent> equivalent = KeyEquivalentOf(column);
    // No key: an empty key equivalent, as Qt gives an item without one.
    item.keyEquivalent = equivalent ? equivalent->Key.toNSString() : @"";
    item.keyEquivalentModifierMask = equivalent
                                         ? static_cast<NSEventModifierFlags>(equivalent->Modifiers)
                                         : NSEventModifierFlagCommand;
}

std::optional<KeyChord> ChordOfKeyDown(NSEvent* event) {
    return KeyMatcher::ChordOf(KeyPressOf(event));
}

bool HoldsKeyDown(NSEvent* event, const api::KeymapService& keymap) {
    if (event.type != NSEventTypeKeyDown || !keymap.IsLoaded()) {
        return false;
    }
    // The layout as the press will show it to KeyMatcher, which observes it
    // before it names the chord: the first letter after a switch of layouts
    // is named by the new one.
    KeyMatcher::ObserveLayoutOf(KeyPressOf(event));
    const std::optional<KeyChord> chord = ChordOfKeyDown(event);
    return chord && keymap.Binds(*chord);
}

bool FilterKeyDown(void* message, const api::KeymapService& keymap) {
    NSEvent* const event = (__bridge NSEvent*)message;
    if (event.type != NSEventTypeKeyDown) {
        return false;
    }
    // A key window of Qt only, whichever (a popup window too, and with no
    // focus window of Qt): a panel of AppKit (an open or save panel) keeps its
    // keys and the menu's.
    NSWindow* const key = NSApp.keyWindow;
    if (!IsQtWindow(key)) {
        return false;
    }
    if (!HoldsKeyDown(event, keymap)) {
        return false;
    }
    // The way Qt hands on a press that it holds from a menu item
    // (qcocoansmenu.mm, menuHasKeyEquivalent:): QNSWindow -sendEvent: gives it
    // to its QNSView, whose -keyDown: makes Qt's shortcut override and key
    // press of it (qnsview_keys.mm, handleKeyEvent:).
    [key sendEvent:event];
    return true;
}

}  // namespace roost::native_menu
