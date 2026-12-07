#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>

namespace roost {

// What the macOS menu bar of the window (Main.qml) needs of AppKit that Qt
// Quick Controls has not got, a type of the module Roost.Shell: the Window
// menu as the list of the application's windows, Minimize, Zoom and Bring All
// to Front, and no "Enter Full Screen" item of AppKit's beside the window's
// own. Minimize and Zoom act on the key window, as in every Mac application:
// the settings window has the bar of the main one. It
// does nothing on another platform, and on macOS with another platform plugin
// than Cocoa (the tests' offscreen). GUI thread only.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class NativeMenuBar : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    // Keeps AppKit from adding "Enter Full Screen" to the View menu: the
    // window has its own (a default of this run only, in no file).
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

private:
    // Whether the windows are AppKit's: the Cocoa platform plugin.
    static bool IsCocoa();
};
// NOLINTEND(readability-identifier-naming)

// The AppKit side, in native_menu_bar_macos.mm, a stub elsewhere.
namespace native_menu {

void HideFullScreenItem();
void AdoptWindowsMenu(const QString& title);
void BringAllToFront();
void Minimize();
void Zoom();

}  // namespace native_menu

}  // namespace roost
