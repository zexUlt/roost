#pragma once

#include <QIcon>

namespace roost {

// The icon of the window: PNGs of 16 to 512 pixels compiled into the
// executable, the same files that make the hicolor theme of the Linux package
// (packaging/linux/icons). PNG, not SVG, so that the window needs no image
// plugin for it.
QIcon WindowIcon();

// Sets WindowIcon() as the icon of every window of the application: under X11
// it is _NET_WM_ICON. Does nothing on macOS: there the Dock and the app
// switcher take the icon from the bundle (CFBundleIconFile, roost.icns), and
// an application icon set from Qt would replace it while the app runs. Call
// after the QGuiApplication is made.
void InstallWindowIcon();

}  // namespace roost
