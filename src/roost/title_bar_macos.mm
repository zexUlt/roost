#include "roost/title_bar.hpp"

#import <AppKit/AppKit.h>

#include <QGuiApplication>
#include <QLatin1String>

namespace {

// The NSWindow of a QWindow (its winId is the NSView of the client area), or
// nil before Qt has made the native window: winId() is not called then, as it
// would make one. Nil under any platform but cocoa too (the tests run
// offscreen, where winId is a number, not a view).
NSWindow* NativeWindow(QWindow* window) {
    if (window == nullptr || window->handle() == nullptr ||
        QGuiApplication::platformName() != QLatin1String("cocoa")) {
        return nil;
    }
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(window->winId());
    return view.window;
}

}  // namespace

namespace roost {

void TitleBar::hideTitle(QWindow* window) const {
    NSWindow* native = NativeWindow(window);
    if (native != nil) {
        native.titleVisibility = NSWindowTitleHidden;
    }
}

qreal TitleBar::buttonsRight(QWindow* window) const {
    NSWindow* native = NativeWindow(window);
    NSButton* zoom = native == nil ? nil : [native standardWindowButton:NSWindowZoomButton];
    if (zoom == nil || zoom.hidden) {
        return 0;
    }
    // In the window's coordinates, whose x runs from its left edge as Qt's
    // does; an empty frame is a bar not laid out yet.
    const NSRect frame = [zoom convertRect:zoom.bounds toView:nil];
    return frame.size.width > 0 ? NSMaxX(frame) : 0;
}

// As iTerm2 does for its own title bar (NSWindow+iTerm.m,
// it_titleBarDoubleClick), with public API only: Fill has none, so it zooms.
void TitleBar::doubleClick(QWindow* window) const {
    NSWindow* native = NativeWindow(window);
    if (native == nil) {
        return;
    }
    NSString* action =
        [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
    if ([action isEqualToString:@"Minimize"]) {
        [native performMiniaturize:nil];
    } else if (![action isEqualToString:@"None"]) {
        [native performZoom:nil];
    }
}

}  // namespace roost
