#include "roost/title_bar.hpp"

#import <AppKit/AppKit.h>

#include <QEvent>
#include <QGuiApplication>
#include <QLatin1String>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QQuickWindow>

namespace {

// PROBE diagnostics: every line starts with "titlebar:", to grep the
// terminal for.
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

const char* ClassOf(id object) {
    return object == nil ? "nil" : NSStringFromClass([object class]).UTF8String;
}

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

// Whether a point of the window (its own coordinates, as an event has them)
// is on one of the traffic lights: they lie over the strip, and a press on
// them is AppKit's, not a drag.
static bool OnWindowButton(NSWindow* native, NSPoint point) {
    for (NSWindowButton kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [native standardWindowButton:kind];
        if (button != nil && !button.hidden &&
            NSPointInRect(point, [button convertRect:button.bounds toView:nil])) {
            return true;
        }
    }
    return false;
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
                                       // QNSView is flipped: its points are the window's of Qt.
                                       const NSPoint at = [view convertPoint:event.locationInWindow
                                                                    fromView:nil];
                                       const QPointF point(at.x, at.y);

                                       if (event.type == NSEventTypeLeftMouseUp) {
                                           const bool took = self->Took_;
                                           self->Took_ = false;
                                           if (took || self->InStrip(point)) {
                                               qCInfo(TitleBarCategory,
                                                      "titlebar: up at (%.0f, %.0f) %s", at.x, at.y,
                                                      took ? "taken (its press was taken)"
                                                           : "to Qt");
                                           }
                                           return took ? nil : event;
                                       }

                                       self->Took_ = false;
                                       const bool fullScreen =
                                           (native.styleMask & NSWindowStyleMaskFullScreen) != 0;
                                       const bool onButton =
                                           OnWindowButton(native, event.locationInWindow);
                                       const bool empty =
                                           !fullScreen && !onButton && self->EmptyStripAt(point);
                                       if (self->InStrip(point)) {
                                           NSView* frame = native.contentView.superview;
                                           // The frame view has no superview: its hitTest takes
                                           // the point in the window's coordinates.
                                           NSView* hit = [frame hitTest:event.locationInWindow];
                                           const char* what = onButton ? "to AppKit (window button)"
                                                              : !empty ? (fullScreen
                                                                              ? "to Qt (full screen)"
                                                                              : "to Qt (control)")
                                                              : event.clickCount == 2
                                                                  ? "taken: double click"
                                                                  : "taken: drag";
                                           qCInfo(TitleBarCategory,
                                                  "titlebar: down at (%.0f, %.0f) clicks %ld key %s "
                                                  "hit %s content %s qtview %s, %s",
                                                  at.x, at.y, static_cast<long>(event.clickCount),
                                                  native.isKeyWindow ? "yes" : "no", ClassOf(hit),
                                                  ClassOf(native.contentView), ClassOf(view), what);
                                       }
                                       if (!empty) {
                                           return event;
                                       }
                                       self->Took_ = true;
                                       if (event.clickCount == 2) {
                                           qCInfo(TitleBarCategory, "titlebar: double click: %s",
                                                  DoubleClick(native));
                                           return nil;
                                       }
                                       // The press does not reach the window, which would make
                                       // itself key on it.
                                       if (!native.isKeyWindow) {
                                           [native makeKeyAndOrderFront:nil];
                                       }
                                       const NSRect before = native.frame;
                                       [native performWindowDragWithEvent:event];
                                       const NSRect after = native.frame;
                                       qCInfo(TitleBarCategory,
                                              "titlebar: drag returned, moved by (%.0f, %.0f) "
                                              "while in it",
                                              NSMinX(after) - NSMinX(before),
                                              NSMinY(after) - NSMinY(before));
                                       return nil;
                                     }];
    Monitor_ = (__bridge_retained void*)monitor;
    qCInfo(TitleBarCategory, "titlebar: monitor on");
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

void TitleBar::FollowWindow() {
    QWindow* window = Strip_ == nullptr ? nullptr : Strip_->window();
    if (window == Filtered_.data()) {
        return;
    }
    if (Filtered_ != nullptr) {
        Filtered_->removeEventFilter(this);
    }
    Filtered_ = window;
    if (window != nullptr && IsCocoa()) {
        window->installEventFilter(this);
    }
}

bool TitleBar::eventFilter(QObject* watched, QEvent* event) {
    const QEvent::Type type = event->type();
    if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease ||
        type == QEvent::MouseButtonDblClick) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const QPointF point = mouse->scenePosition();
        if (InStrip(point)) {
            QQuickItem* item = ItemAt(point);
            const char* name = type == QEvent::MouseButtonPress     ? "press"
                               : type == QEvent::MouseButtonRelease ? "release"
                                                                    : "double click";
            qCInfo(TitleBarCategory,
                   "titlebar: qt %s at (%.0f, %.0f) buttons %d, item %s \"%s\" takes buttons %d",
                   name, point.x(), point.y(), static_cast<int>(mouse->buttons()),
                   item == nullptr ? "none" : item->metaObject()->className(),
                   item == nullptr ? "" : qPrintable(item->objectName()),
                   item == nullptr ? 0 : static_cast<int>(item->acceptedMouseButtons()));
        }
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace roost
