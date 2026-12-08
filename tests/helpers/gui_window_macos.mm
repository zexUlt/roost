// The macOS side of the GUI test helpers (gui_window.hpp): AppKit for what
// the window says, Core Graphics for the events and for the window server.

#include "helpers/gui_window.hpp"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

#include <atomic>
#include <memory>

namespace roost::testing {

namespace {

// The NSWindow of a QWindow, nil before Qt has made it: winId() is not called
// then, as it would make one.
NSWindow* NativeWindow(QWindow* window) {
    if (window == nullptr || window->handle() == nullptr) {
        return nil;
    }
    auto* view = (__bridge NSView*)reinterpret_cast<void*>(window->winId());
    return view.window;
}

// A rectangle of AppKit's screen space (the origin at the bottom left of the
// main display, y up) in that of Core Graphics and Qt (top left, y down).
QRectF FromAppKit(NSRect rect) {
    const CGFloat height = NSScreen.screens.firstObject.frame.size.height;
    return {rect.origin.x, height - NSMaxY(rect), rect.size.width, rect.size.height};
}

NSString* const DOUBLE_CLICK_KEY = @"AppleActionOnDoubleClick";

void PostMouse(CGEventType type, QPointF at, int clickCount, bool option) {
    CGEventRef event =
        CGEventCreateMouseEvent(nullptr, type, CGPointMake(at.x(), at.y()), kCGMouseButtonLeft);
    if (event == nullptr) {
        return;
    }
    if (clickCount > 0) {
        CGEventSetIntegerValueField(event, kCGMouseEventClickState, clickCount);
    }
    CGEventSetFlags(event, option ? kCGEventFlagMaskAlternate : 0);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

}  // namespace

NativeWindowState NativeStateOf(QWindow* window) {
    NativeWindowState state;
    NSWindow* native = NativeWindow(window);
    if (native == nil) {
        return state;
    }
    state.Frame = FromAppKit(native.frame);
    if (native.screen != nil) {
        state.VisibleFrame = FromAppKit(native.screen.visibleFrame);
    }
    state.Visible = native.isVisible;
    state.Key = native.isKeyWindow;
    state.Zoomed = native.isZoomed;
    state.Miniaturized = native.isMiniaturized;
    state.FullScreen = (native.styleMask & NSWindowStyleMaskFullScreen) != 0;
    state.TitleHidden = native.titleVisibility == NSWindowTitleHidden;
    state.Number = native.windowNumber;
    return state;
}

QRectF ScreenRectOf(QWindow* window, EWindowButton button) {
    NSWindow* native = NativeWindow(window);
    if (native == nil) {
        return {};
    }
    NSWindowButton kind = NSWindowCloseButton;
    switch (button) {
        case EWindowButton::Close:
            kind = NSWindowCloseButton;
            break;
        case EWindowButton::Minimize:
            kind = NSWindowMiniaturizeButton;
            break;
        case EWindowButton::Zoom:
            kind = NSWindowZoomButton;
            break;
    }
    NSButton* view = [native standardWindowButton:kind];
    if (view == nil || view.hidden || view.window != native) {
        return {};
    }
    return FromAppKit([native convertRectToScreen:[view convertRect:view.bounds toView:nil]]);
}

std::optional<QRectF> ServerFrameOf(std::int64_t windowNumber) {
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow,
                                                 static_cast<CGWindowID>(windowNumber));
    if (list == nullptr) {
        return std::nullopt;
    }
    std::optional<QRectF> frame;
    if (CFArrayGetCount(list) > 0) {
        auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, 0));
        auto bounds = static_cast<CFDictionaryRef>(CFDictionaryGetValue(info, kCGWindowBounds));
        CGRect rect;
        if (bounds != nullptr && CGRectMakeWithDictionaryRepresentation(bounds, &rect)) {
            frame = QRectF(rect.origin.x, rect.origin.y, rect.size.width, rect.size.height);
        }
    }
    CFRelease(list);
    return frame;
}

bool CanPostEvents() { return CGPreflightPostEventAccess(); }

QRectF MainDisplay() {
    const CGRect bounds = CGDisplayBounds(CGMainDisplayID());
    return {bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height};
}

void ToggleFullScreen(QWindow* window) { [NativeWindow(window) toggleFullScreen:nil]; }

struct FullScreenEvents::State {
    std::atomic<int> Entered = 0;
    std::atomic<int> Left = 0;
    NSWindow* Window = nil;
    id EnterObserver = nil;
    id ExitObserver = nil;
};

FullScreenEvents::FullScreenEvents(QWindow* window) : State_(std::make_unique<State>()) {
    State* const state = State_.get();
    state->Window = NativeWindow(window);
    if (state->Window == nil) {
        return;
    }
    NSNotificationCenter* const center = NSNotificationCenter.defaultCenter;
    state->EnterObserver = [center addObserverForName:NSWindowDidEnterFullScreenNotification
                                               object:state->Window
                                                queue:nil
                                           usingBlock:^(NSNotification*) { ++state->Entered; }];
    state->ExitObserver = [center addObserverForName:NSWindowDidExitFullScreenNotification
                                              object:state->Window
                                               queue:nil
                                          usingBlock:^(NSNotification*) { ++state->Left; }];
}

FullScreenEvents::~FullScreenEvents() {
    NSNotificationCenter* const center = NSNotificationCenter.defaultCenter;
    if (State_->EnterObserver != nil) {
        [center removeObserver:State_->EnterObserver];
    }
    if (State_->ExitObserver != nil) {
        [center removeObserver:State_->ExitObserver];
    }
}

int FullScreenEvents::Entered() const { return State_->Entered; }

int FullScreenEvents::Left() const { return State_->Left; }

// setObject:forKey: and removeObjectForKey: of the standard defaults write the
// domain of the application, here the test binary's own; it comes before the
// global domain, where System Settings keeps the value.
ScopedDoubleClickAction::ScopedDoubleClickAction(const QString& action) {
    [NSUserDefaults.standardUserDefaults setObject:action.toNSString() forKey:DOUBLE_CLICK_KEY];
}

ScopedDoubleClickAction::~ScopedDoubleClickAction() {
    [NSUserDefaults.standardUserDefaults removeObjectForKey:DOUBLE_CLICK_KEY];
}

void PostMouseMove(QPointF at) { PostMouse(kCGEventMouseMoved, at, 0, false); }

void PostMouseDown(QPointF at, int clickCount, bool option) {
    PostMouse(kCGEventLeftMouseDown, at, clickCount, option);
}

void PostMouseDrag(QPointF at) { PostMouse(kCGEventLeftMouseDragged, at, 1, false); }

void PostMouseUp(QPointF at, int clickCount, bool option) {
    PostMouse(kCGEventLeftMouseUp, at, clickCount, option);
}

void PostOption(bool down) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, kVK_Option, down);
    if (event == nullptr) {
        return;
    }
    CGEventSetFlags(event, down ? kCGEventFlagMaskAlternate : 0);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

}  // namespace roost::testing
