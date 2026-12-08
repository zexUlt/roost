// The macOS side of the GUI test helpers (gui_window.hpp): AppKit for what
// the window says, Core Graphics for the events and for the window server,
// the accessibility API for what VoiceOver reads, Text Input Sources for the
// keyboard layout.

#include "helpers/gui_window.hpp"

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QCoreApplication>

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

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

namespace {

// The limit of a wait for the application, not a guess of its length.
constexpr int KEY_TIMEOUT_MS = 10000;
// Accessibility answers of the application to its own requests.
constexpr float ACCESSIBILITY_TIMEOUT_S = 5.0F;
// How often the menu bar is asked again while it has no items.
constexpr int ACCESSIBILITY_POLL_MS = 100;

// The modifier keys, in the order a hand puts them down.
struct ModifierKey {
    Qt::KeyboardModifier Modifier;
    CGKeyCode Code;
    CGEventFlags Flag;
};
constexpr ModifierKey MODIFIER_KEYS[] = {
    {Qt::ControlModifier, kVK_Command, kCGEventFlagMaskCommand},
    {Qt::ShiftModifier, kVK_Shift, kCGEventFlagMaskShift},
    {Qt::AltModifier, kVK_Option, kCGEventFlagMaskAlternate},
    {Qt::MetaModifier, kVK_Control, kCGEventFlagMaskControl},
};

constexpr NSEventModifierFlags HELD_FLAGS = NSEventModifierFlagCommand | NSEventModifierFlagShift |
                                            NSEventModifierFlagOption |
                                            NSEventModifierFlagControl;

void PostKey(CGKeyCode code, bool down, CGEventFlags flags, bool repeat) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, code, down);
    if (event == nullptr) {
        return;
    }
    CGEventSetFlags(event, flags);
    if (repeat) {
        CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, 1);
    }
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

bool IsModifierKey(unsigned short code) {
    for (const ModifierKey& key : MODIFIER_KEYS) {
        if (key.Code == code) {
            return true;
        }
    }
    return false;
}

// The menu of the main menu titled `title`; the application menu for "".
NSMenu* MainMenuTitled(const QString& title) {
    NSArray<NSMenuItem*>* const items = NSApp.mainMenu.itemArray;
    if (items.count == 0) {
        return nil;
    }
    if (title.isEmpty()) {
        return items.firstObject.submenu;
    }
    NSString* const wanted = title.toNSString();
    for (NSMenuItem* item in items) {
        if ([item.title isEqualToString:wanted]) {
            return item.submenu;
        }
    }
    return nil;
}

NSArray* ChildrenOf(AXUIElementRef element, AXError* error = nullptr) {
    CFTypeRef value = nullptr;
    const AXError copied = AXUIElementCopyAttributeValue(element, kAXChildrenAttribute, &value);
    if (error != nullptr) {
        *error = copied;
    }
    if (copied != kAXErrorSuccess || value == nullptr) {
        return @[];
    }
    id children = CFBridgingRelease(value);
    return [children isKindOfClass:[NSArray class]] ? children : @[];
}

QString TitleOf(AXUIElementRef element) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, kAXTitleAttribute, &value) != kAXErrorSuccess ||
        value == nullptr) {
        return {};
    }
    id title = CFBridgingRelease(value);
    return [title isKindOfClass:[NSString class]] ? QString::fromNSString(title) : QString();
}

// On a thread that is not the GUI thread: the application answers there.
AccessibleMenu ReadAccessibleMenu(const QString& menuTitle) {
    AccessibleMenu menu;
    id application = CFBridgingRelease(AXUIElementCreateApplication(getpid()));
    auto* const app = (__bridge AXUIElementRef)application;
    AXUIElementSetMessagingTimeout(app, ACCESSIBILITY_TIMEOUT_S);
    CFTypeRef value = nullptr;
    const AXError error = AXUIElementCopyAttributeValue(app, kAXMenuBarAttribute, &value);
    if (error != kAXErrorSuccess || value == nullptr) {
        menu.Error = QStringLiteral("no menu bar: AXError %1").arg(int(error));
        return menu;
    }
    id bar = CFBridgingRelease(value);
    // The bar may answer with no items for a while after the window shows:
    // asked again until it has some, within the time of a wait.
    AXError barError = kAXErrorSuccess;
    NSArray* barItems = ChildrenOf((__bridge AXUIElementRef)bar, &barError);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(KEY_TIMEOUT_MS);
    while (barItems.count == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(ACCESSIBILITY_POLL_MS));
        barItems = ChildrenOf((__bridge AXUIElementRef)bar, &barError);
    }
    QStringList bars;
    for (id barItem in barItems) {
        const QString title = TitleOf((__bridge AXUIElementRef)barItem);
        bars.append(title);
        if (title != menuTitle) {
            continue;
        }
        for (id list in ChildrenOf((__bridge AXUIElementRef)barItem)) {
            for (id item in ChildrenOf((__bridge AXUIElementRef)list)) {
                const QString itemTitle = TitleOf((__bridge AXUIElementRef)item);
                if (!itemTitle.isEmpty()) {
                    menu.Titles.append(itemTitle);
                }
            }
        }
        if (menu.Titles.isEmpty()) {
            menu.Error = QStringLiteral("no titled items in %1").arg(menuTitle);
        }
        return menu;
    }
    menu.Error = QStringLiteral("no %1 in the menu bar [%2], AXError %3")
                     .arg(menuTitle, bars.join(u", "))
                     .arg(int(barError));
    return menu;
}

QString IdOf(TISInputSourceRef source) {
    const auto value =
        static_cast<CFStringRef>(TISGetInputSourceProperty(source, kTISPropertyInputSourceID));
    return value == nullptr ? QString() : QString::fromCFString(value);
}

}  // namespace

struct SystemKeyboard::State final : QAbstractNativeEventFilter {
    // The presses whose last event the application took: the release of the
    // last modifier, or the release of a key pressed without one.
    int ModifiersReleased = 0;
    int KeysReleased = 0;
    int KeyDowns = 0;
    int RepeatedKeyDowns = 0;
    QString Ignoring;

    bool nativeEventFilter(const QByteArray& eventType, void* message,
                           qintptr* /*result*/) override {
        // The events of -[NSApplication sendEvent:] (qcocoaapplication.mm,
        // qt_filterEvent), where AppKit's key equivalents are matched.
        if (eventType != QByteArrayLiteral("mac_generic_NSEvent")) {
            return false;
        }
        NSEvent* const event = (__bridge NSEvent*)message;
        switch (event.type) {
            case NSEventTypeKeyDown:
                Ignoring = QString::fromNSString(event.charactersIgnoringModifiers);
                ++KeyDowns;
                RepeatedKeyDowns += event.ARepeat ? 1 : 0;
                break;
            case NSEventTypeKeyUp:
                if (IsModifierKey(event.keyCode)) {
                    if ((event.modifierFlags & HELD_FLAGS) == 0) {
                        ++ModifiersReleased;
                    }
                } else {
                    ++KeysReleased;
                }
                break;
            case NSEventTypeFlagsChanged:
                if ((event.modifierFlags & HELD_FLAGS) == 0) {
                    ++ModifiersReleased;
                }
                break;
            default:
                break;
        }
        return false;
    }
};

SystemKeyboard::SystemKeyboard() : State_(std::make_unique<State>()) {
    QCoreApplication::instance()->installNativeEventFilter(State_.get());
}

SystemKeyboard::~SystemKeyboard() {
    if (QCoreApplication::instance() != nullptr) {
        QCoreApplication::instance()->removeNativeEventFilter(State_.get());
    }
}

bool SystemKeyboard::Press(quint16 keyCode, Qt::KeyboardModifiers modifiers, int repeats) {
    State* const state = State_.get();
    const bool held = modifiers != Qt::NoModifier;
    const auto ends = [state, held] {
        return held ? state->ModifiersReleased : state->KeysReleased;
    };
    const int before = ends();
    CGEventFlags flags = 0;
    QList<const ModifierKey*> down;
    for (const ModifierKey& key : MODIFIER_KEYS) {
        if (modifiers.testFlag(key.Modifier)) {
            flags |= key.Flag;
            PostKey(key.Code, true, flags, false);
            down.append(&key);
        }
    }
    // Each key-down after the one before it was taken: posted at once, the
    // auto-repeats did not all reach the application (one or both of two lost
    // in CI run 48001052284), as a held key loses them when the application
    // falls behind.
    const auto taken = [state](int downs) {
        return QTest::qWaitFor([state, downs] { return state->KeyDowns > downs; },
                               KEY_TIMEOUT_MS);
    };
    bool all = true;
    for (int i = 0; i <= repeats && all; ++i) {
        const int downs = state->KeyDowns;
        PostKey(keyCode, true, flags, i > 0);
        all = taken(downs);
    }
    PostKey(keyCode, false, flags, false);
    for (auto key = down.crbegin(); key != down.crend(); ++key) {
        flags &= ~(*key)->Flag;
        PostKey((*key)->Code, false, flags, false);
    }
    return QTest::qWaitFor([&ends, before] { return ends() > before; }, KEY_TIMEOUT_MS) &&
           all;
}

QString SystemKeyboard::LastCharactersIgnoringModifiers() const { return State_->Ignoring; }

int SystemKeyboard::KeyDowns() const { return State_->KeyDowns; }

int SystemKeyboard::RepeatedKeyDowns() const { return State_->RepeatedKeyDowns; }

QList<NativeMenuItem> NativeMenuItems(const QString& menuTitle) {
    QList<NativeMenuItem> items;
    NSMenu* const menu = MainMenuTitled(menuTitle);
    if (menu == nil) {
        return items;
    }
    [menu update];
    for (NSMenuItem* item in menu.itemArray) {
        items.append({.Title = QString::fromNSString(item.title),
                      .Key = QString::fromNSString(item.keyEquivalent),
                      .Modifiers = item.keyEquivalentModifierMask,
                      .Hidden = item.hidden != NO,
                      .Enabled = item.enabled != NO,
                      .Separator = item.separatorItem != NO});
    }
    return items;
}

WindowsMenuState WindowsMenu() {
    WindowsMenuState state;
    NSMenu* const menu = NSApp.windowsMenu;
    if (menu == nil) {
        return state;
    }
    for (NSMenuItem* item in NSApp.mainMenu.itemArray) {
        if (item.submenu == menu) {
            state.Title = QString::fromNSString(item.title);
        }
    }
    for (NSMenuItem* item in menu.itemArray) {
        if ([item.target isKindOfClass:[NSWindow class]]) {
            NSWindow* const window = item.target;
            state.Windows.append(window.windowNumber);
        }
    }
    return state;
}

AccessibleMenu AccessibleMenuOf(const QString& menuTitle) {
    auto result = std::make_shared<AccessibleMenu>();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([menuTitle, result, done] {
        @autoreleasepool {
            *result = ReadAccessibleMenu(menuTitle);
        }
        done->store(true);
    });
    // Each request has its own timeout, so the thread ends; this keeps the
    // GUI thread answering meanwhile.
    const bool ended = QTest::qWaitFor([&done] { return done->load(); }, 6 * KEY_TIMEOUT_MS);
    thread.join();
    if (!ended && result->Error.isEmpty()) {
        result->Error = QStringLiteral("the accessibility API did not answer in time");
    }
    return *result;
}

bool AccessibilityTrusted() { return AXIsProcessTrusted(); }

QString CurrentInputSource() {
    TISInputSourceRef source = TISCopyCurrentKeyboardInputSource();
    if (source == nullptr) {
        return {};
    }
    const QString id = IdOf(source);
    CFRelease(source);
    return id;
}

struct ScopedInputSource::State {
    TISInputSourceRef Previous = nullptr;
    TISInputSourceRef Source = nullptr;
    // Enabled here, so disabled again at the end.
    bool Enabled = false;
    QString Error;
};

ScopedInputSource::ScopedInputSource(const QString& id) : State_(std::make_unique<State>()) {
    State* const state = State_.get();
    state->Previous = TISCopyCurrentKeyboardInputSource();
    NSDictionary* const filter =
        @{(__bridge NSString*)kTISPropertyInputSourceID : id.toNSString()};
    CFArrayRef list = TISCreateInputSourceList((__bridge CFDictionaryRef)filter, true);
    if (list == nullptr || CFArrayGetCount(list) == 0) {
        state->Error = QStringLiteral("no input source %1 on this Mac").arg(id);
        if (list != nullptr) {
            CFRelease(list);
        }
        return;
    }
    state->Source = static_cast<TISInputSourceRef>(
        const_cast<void*>(CFRetain(CFArrayGetValueAtIndex(list, 0))));
    CFRelease(list);
    const auto enabled = static_cast<CFBooleanRef>(
        TISGetInputSourceProperty(state->Source, kTISPropertyInputSourceIsEnabled));
    if (enabled != kCFBooleanTrue) {
        const OSStatus status = TISEnableInputSource(state->Source);
        if (status != noErr) {
            state->Error = QStringLiteral("TISEnableInputSource(%1): %2").arg(id).arg(status);
            return;
        }
        state->Enabled = true;
    }
    const OSStatus status = TISSelectInputSource(state->Source);
    if (status != noErr) {
        state->Error = QStringLiteral("TISSelectInputSource(%1): %2").arg(id).arg(status);
    }
}

ScopedInputSource::~ScopedInputSource() {
    State* const state = State_.get();
    if (state->Previous != nullptr) {
        TISSelectInputSource(state->Previous);
        CFRelease(state->Previous);
    }
    if (state->Source != nullptr) {
        if (state->Enabled) {
            TISDisableInputSource(state->Source);
        }
        CFRelease(state->Source);
    }
}

QString ScopedInputSource::Error() const { return State_->Error; }

}  // namespace roost::testing
