#pragma once

#include <QtQml/qqmlregistration.h>
#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include <optional>

#include "api/keymap_service.hpp"
#include "core/key_chord.hpp"

#ifdef __OBJC__
@class NSEvent;
#endif

namespace roost {

// What the macOS menu bar of the window (Main.qml) needs of AppKit that Qt
// Quick Controls has not got, a type of the module Roost.Shell: the Window
// menu as the list of the application's windows, Minimize, Zoom and Bring All
// to Front, no "Enter Full Screen" item of AppKit's beside the window's own,
// the title "Settings…" and the key of the table on the item "Settings…", and
// no role of the application menu for any other item. Minimize and Zoom act
// on the key window, as in every Mac application:
// the settings window has the bar of the main one. It does nothing on another
// platform, and on macOS with another platform plugin than Cocoa (the tests'
// offscreen). GUI thread only.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class NativeMenuBar : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    // Keeps AppKit from adding "Enter Full Screen" to the View menu: the
    // window has its own (a default of this run only, in no file). Titles the
    // item "Settings…" as macOS does (native_menu::UseSettingsTitle). Keeps
    // the U+2060 of withoutRole from what VoiceOver reads
    // (native_menu::KeepAccessibleTitles).
    explicit NativeMenuBar(QObject* parent = nullptr);

    // Makes the menu titled `title` of the application's main menu the menu
    // where AppKit lists the windows. Qt sets the main menu when a window
    // becomes active; call it after that.
    Q_INVOKABLE void adoptWindowsMenu(const QString& title) const;
    // Every window of the application in front of the others' (Window →
    // Bring All to Front).
    Q_INVOKABLE void bringAllToFront() const;
    // The key window into the Dock (Window → Minimize).
    Q_INVOKABLE void minimize() const;
    // The key window between its size and the largest one for the screen, as
    // its green button does (Window → Zoom).
    Q_INVOKABLE void zoom() const;
    // Gives the item "Settings…" of the application menu the key `column` (the
    // key column's text, QKeySequence::NativeText; "" for none). Qt merges the
    // item there and gives it Cmd+, whatever its text says
    // (QCocoaMenuItem::mergeAccel); call it after Qt has synced the item: when
    // its text changes and when the bar is the application's again.
    Q_INVOKABLE void setSettingsKey(const QString& column) const;
    // The text of an item that must stay in its own menu (every item but
    // "About roost" and "Settings…"): native_menu::WithoutRole.
    Q_INVOKABLE static QString withoutRole(const QString& text);

private:
    // Whether the windows are AppKit's: the Cocoa platform plugin.
    static bool IsCocoa();
};
// NOLINTEND(readability-identifier-naming)

// Hands a key press that the keymap table binds to the window before AppKit
// looks for a menu item with it as its key equivalent (design.md §16, "Меню
// macOS"). AppKit matches the key equivalents of the items before the key
// window sees the press, and Qt's check of them (QCocoaNSMenuDelegate
// menuHasKeyEquivalent:) misses a key with Shift, Backspace and a key with
// Alt: the item would run without the table. The filter is Qt's native one,
// called in -[NSApplication sendEvent:] before AppKit's own work
// (qcocoaapplication.mm, qt_filterEvent): a key-down whose chord the table
// binds, in any panel type, while a window of Qt (any, a popup too) is the
// key window, goes to the key window ([NSWindow sendEvent:], as Qt does with
// a press it holds from a menu), which makes it a key press of Qt; the filter
// swallows it, so no item runs. There KeyMatcher decides it as any press
// (panel type, dialog, shortcutsFirst, repeat). A key the table does not bind
// keeps its item (Cmd+Q, Cmd+H). So that a press reaches an item by the key
// equivalent the item shows only, the filter turns off AppKit's localization
// of key equivalents (native_menu::KeepKeyEquivalents). Installed on the
// Cocoa platform only. GUI thread only.
class MenuKeyFilter final : public QAbstractNativeEventFilter {
public:
    // `keymap` must outlive the filter.
    explicit MenuKeyFilter(const api::KeymapService& keymap);
    ~MenuKeyFilter() override;

    MenuKeyFilter(const MenuKeyFilter&) = delete;
    MenuKeyFilter& operator=(const MenuKeyFilter&) = delete;
    MenuKeyFilter(MenuKeyFilter&&) = delete;
    MenuKeyFilter& operator=(MenuKeyFilter&&) = delete;

    bool nativeEventFilter(const QByteArray& eventType, void* message,
                           qintptr* result) override;

private:
    const api::KeymapService& Keymap_;
    bool Installed_ = false;
};

namespace native_menu {

// The key equivalent of a native item as Qt makes it from the key column's
// text (QCocoaMenuItem::sync): the character of the key (a letter in lower
// case, the private characters of AppKit for the named keys) and the mask of
// NSEventModifierFlags. Nothing for a text that is not one key. In
// native_menu_bar.cpp, on every platform.
struct KeyEquivalent {
    QString Key;
    quint64 Modifiers = 0;

    bool operator==(const KeyEquivalent&) const = default;
};
std::optional<KeyEquivalent> KeyEquivalentOf(const QString& column);

// The text of an item (the title, and the key after a tab) that Qt's text
// heuristic gives no role. Qt Quick Controls has no role for an item: it sets
// QPlatformMenuItem::TextHeuristicRole on every sync of a native item
// (qquicknativemenuitem.cpp, QQuickNativeMenuItem::sync), and the Cocoa
// plugin then takes the role from the text (qcocoamenuitem.mm,
// detectMenuRole): "About…" for the item About of the application menu,
// "Options…", "Settings…" for its Preferences, "Quit…" and "Exit…" for its
// Quit, "Copy" and the like for the items of the system's Edit menu. Such an
// item leaves its menu for the application menu and runs on Cmd+Q, and Qt
// leaves Quit hidden when its text changes back. A text the heuristic would
// match gets an invisible character (U+2060) before the title and after it;
// any other text stays as it is. In native_menu_bar.cpp, on every platform.
QString WithoutRole(const QString& text);

// Titles the item of the application menu that Qt merges "Settings…" into as
// macOS 13 and later do, "Settings…", in place of Qt's "Preferences...": a
// translator of the source Qt titles it from (qcocoamenuitem.mm,
// qt_mac_applicationmenu_string, read on every sync of the item and every
// change of the bar). Once per application.
void UseSettingsTitle();

// The AppKit side, in native_menu_bar_macos.mm, a stub elsewhere.
void HideFullScreenItem();
// Turns off AppKit's localization of key equivalents
// (NSMenuItem.allowsAutomaticKeyEquivalentLocalization, macOS 12 and later):
// on another layout AppKit would move the key equivalent of an item to
// another physical key, whose press the table does not bind, so the item
// would run without the table. For every item of the main menu now and every
// item put in a menu later (NSMenuDidAddItemNotification), with the items of
// its submenus. Qt does not turn it off. Once per process.
void KeepKeyEquivalents();
// Takes the U+2060 of WithoutRole out of the AppKit title of an item
// (NSMenuItem.title), which the accessibility API gives VoiceOver as it is;
// Qt has found the role of the item by then and does not look again until
// the item changes, when this runs again. For every item of the
// main menu now and every item put in a menu or changed later
// (NSMenuDidAddItemNotification, NSMenuDidChangeItemNotification), with the
// items of its submenus. Once per process.
void KeepAccessibleTitles();
void AdoptWindowsMenu(const QString& title);
void BringAllToFront();
void Minimize();
void Zoom();
void SetSettingsKey(const QString& column);
// MenuKeyFilter::nativeEventFilter: whether it handed the event to the key
// window.
bool FilterKeyDown(void* message, const api::KeymapService& keymap);

#ifdef __OBJC__
// The chord of a key-down as KeyMatcher::ChordOf names the key press that Qt
// makes of it (qnsview_keys.mm, KeyEvent::KeyEvent): the key by the
// characters as Qt reads them (with Ctrl or Alt the ones without modifiers,
// else the typed ones) and by the physical key (keyCode), the modifiers by
// modifierFlags. Nothing for a key the table has no name for.
std::optional<KeyChord> ChordOfKeyDown(NSEvent* event);

// The decision of MenuKeyFilter on a key-down, without the key window: the
// table is loaded and binds the chord of the press, in any panel type. Feeds
// the press to KeyMatcher::ObserveLayoutOf first, as KeyMatcher does.
bool HoldsKeyDown(NSEvent* event, const api::KeymapService& keymap);
#endif

}  // namespace native_menu

}  // namespace roost
