#include "roost/title_bar.hpp"

#import <AppKit/AppKit.h>

#include <QGuiApplication>
#include <QLatin1String>
#include <QList>
#include <QLoggingCategory>
#include <QQuickWindow>
#include <QRectF>

namespace {

// Debug lines only (QT_LOGGING_RULES=roost.titlebar.debug=true).
Q_LOGGING_CATEGORY(TitleBarCategory, "roost.titlebar", QtInfoMsg)

bool IsCocoa() { return QGuiApplication::platformName() == QLatin1String("cocoa"); }

// The view of Qt for a QWindow (its winId), or nil before Qt has made the
// native window: winId() is not called then, as it would make one. Nil under
// any platform but cocoa too (the tests run offscreen, where winId is a
// number, not a view).
NSView* QtView(QWindow* window) {
    if (window == nullptr || window->handle() == nullptr || !IsCocoa()) {
        return nil;
    }
    return (__bridge NSView*)reinterpret_cast<void*>(window->winId());
}

NSWindow* NativeWindow(QWindow* window) { return QtView(window).window; }

// What a double click on the title bar does, as System Settings says
// ("Double-click a window's title bar to", AppleActionOnDoubleClick):
// minimize, nothing, or zoom (also when unset or a value it does not know).
// As iTerm2 does for its own title bar (NSWindow+iTerm.m,
// it_titleBarDoubleClick), with public API only: Fill has none, so it zooms.
const char* DoubleClick(NSWindow* window) {
    NSString* action =
        [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
    if ([action isEqualToString:@"Minimize"]) {
        [window performMiniaturize:nil];
        return "minimize";
    }
    if ([action isEqualToString:@"None"]) {
        return "none";
    }
    [window performZoom:nil];
    return "zoom";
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

// The rectangles of the traffic lights in the coordinates of the Qt view,
// which run from the window's top left as the scene's of Qt do (QNSView is
// flipped): they lie over the strip, and a press on them is AppKit's.
static QList<QRectF> WindowButtonRects(NSWindow* native, NSView* view) {
    QList<QRectF> rects;
    for (NSWindowButton kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [native standardWindowButton:kind];
        if (button != nil && !button.hidden) {
            const NSRect frame = [view convertRect:[button convertRect:button.bounds toView:nil]
                                          fromView:nil];
            rects.append(QRectF(frame.origin.x, frame.origin.y, frame.size.width,
                                frame.size.height));
        }
    }
    return rects;
}

// A local monitor sees each event of the application before NSApplication
// sends it to a window, and the event it returns is the one sent: nil takes
// it from the window, and so from Qt. A left press on the empty strip of our
// window is taken: a second click (clickCount 2, AppKit counts them as for
// its own title bar) does the double-click action, any other starts a drag of
// the window by AppKit with that very press, while it is being handled, as
// AppKit's title bar does. Its release is taken too, so Qt sees neither and
// no button of Qt stays down. In full screen nothing is taken: there is no
// window to move, and the bar slides over the strip.
void TitleBar::Watch() {
    if (Monitor_ != nullptr || !IsCocoa()) {
        return;
    }
    TitleBar* self = this;
    id monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp
                                     handler:^NSEvent*(NSEvent* event) {
                                       QWindow* window =
                                           self->Strip_ == nullptr ? nullptr : self->Strip_->window();
                                       NSView* view = QtView(window);
                                       NSWindow* native = view.window;
                                       if (native == nil || event.window != native) {
                                           return event;
                                       }
                                       if (event.type == NSEventTypeLeftMouseUp) {
                                           const bool took = self->Took_;
                                           self->Took_ = false;
                                           return took ? nil : event;
                                       }

                                       self->Took_ = false;
                                       const bool fullScreen =
                                           (native.styleMask & NSWindowStyleMaskFullScreen) != 0;
                                       // QNSView is flipped: its points are the window's of Qt.
                                       const NSPoint at = [view convertPoint:event.locationInWindow
                                                                    fromView:nil];
                                       if (fullScreen ||
                                           self->PartAt(QPointF(at.x, at.y),
                                                        WindowButtonRects(native, view)) !=
                                               StripPart::Empty) {
                                           return event;
                                       }
                                       self->Took_ = true;
                                       // Before the drag, which may run until the button is
                                       // up: an open popup closes at the press.
                                       emit self->pressed();
                                       if (event.clickCount == 2) {
                                           qCDebug(TitleBarCategory, "double click: %s",
                                                   DoubleClick(native));
                                       } else {
                                           // The press does not reach the window, which would
                                           // make itself key on it.
                                           if (!native.isKeyWindow) {
                                               [native makeKeyAndOrderFront:nil];
                                           }
                                           qCDebug(TitleBarCategory, "drag");
                                           [native performWindowDragWithEvent:event];
                                       }
                                       return nil;
                                     }];
    Monitor_ = (__bridge_retained void*)monitor;
}

void TitleBar::Unwatch() {
    if (Monitor_ == nullptr) {
        return;
    }
    id monitor = (__bridge_transfer id)Monitor_;
    Monitor_ = nullptr;
    Took_ = false;
    [NSEvent removeMonitor:monitor];
}

}  // namespace roost
