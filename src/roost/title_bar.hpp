#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QWindow>

namespace roost {

// PROBE (#704): what the main window needs of the macOS title bar when its
// client area covers the bar (Qt::ExpandedClientAreaHint) and the top strip
// lies in it, a type of the module Roost.Shell. Qt has no API for any of the
// three, so they talk to the NSWindow (title_bar_macos.mm); on other
// platforms they do nothing. GUI thread only.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class TitleBar : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    explicit TitleBar(QObject* parent = nullptr);

    // Hides the text of the title in the bar (NSWindow.titleVisibility); the
    // title stays the window's name in the Window menu and the switcher. Does
    // nothing before the window has its native window.
    Q_INVOKABLE void hideTitle(QWindow* window) const;

    // The right edge of the zoom button (the last of the traffic lights) from
    // the left edge of the window, in the window's units; 0 when it is not
    // known (no native window yet, the bar not laid out, not macOS).
    Q_INVOKABLE qreal buttonsRight(QWindow* window) const;

    // What a double click on the title bar does, as System Settings says
    // ("Double-click a window's title bar to", AppleActionOnDoubleClick):
    // minimize, nothing, or zoom (also when unset or a value it does not
    // know, such as Fill).
    Q_INVOKABLE void doubleClick(QWindow* window) const;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace roost
