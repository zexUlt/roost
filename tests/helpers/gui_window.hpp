// What the GUI tests share: the real window of a test on the window server
// of macOS (QT_QPA_PLATFORM=cocoa, not offscreen), what AppKit says of it, and
// the mouse of the system driven as a person drives it: events posted to the
// HID event tap at points of the screen (CGEventPost), which reach the window
// through the window server, AppKit and its event monitors before Qt.
//
// They open a window and move the pointer, so they run only where nobody
// works: in CI. A GUI test binary without ROOST_GUI_TESTS=1 touches no window
// system and exits with GUI_TEST_SKIPPED, which ctest reports as skipped
// (SKIP_RETURN_CODE in tests/CMakeLists.txt).
//
// Points and rectangles are in Qt's global coordinates, which on macOS are
// those of Core Graphics: points, the origin at the top left of the main
// display, y down.

#pragma once

#include <QGuiApplication>
#include <QObject>
#include <QPointF>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QString>
#include <QTest>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

namespace roost::testing {

inline constexpr const char* GUI_TESTS_VARIABLE = "ROOST_GUI_TESTS";
inline constexpr int GUI_TEST_SKIPPED = 77;

// Whether the GUI tests are asked for: ROOST_GUI_TESTS=1.
bool GuiTestsWanted();

// The main of a GUI test: without the variable, a line on why and
// GUI_TEST_SKIPPED, before any window system is touched; with it the cocoa
// platform (ctest sets offscreen for every test), then the cases. A case may
// close the last window: that ends nothing.
#define ROOST_GUI_TEST_MAIN(TestClass)                     \
    int main(int argc, char** argv) {                      \
        if (!roost::testing::GuiTestsWanted()) {           \
            return roost::testing::SkipGuiTest();          \
        }                                                  \
        qputenv("QT_QPA_PLATFORM", "cocoa");               \
        QGuiApplication app(argc, argv);                   \
        QGuiApplication::setQuitOnLastWindowClosed(false); \
        TestClass test;                                    \
        return QTest::qExec(&test, argc, argv);            \
    }

int SkipGuiTest();

// The rectangle of the item on the screen.
QRectF ScreenRectOf(const QQuickItem* item);

// What AppKit says of the window (its NSWindow).
struct NativeWindowState {
    // The frame on the screen, title bar included.
    QRectF Frame;
    // The part of the screen of the window that the menu bar and the Dock
    // leave (NSScreen.visibleFrame); what zooming fills.
    QRectF VisibleFrame;
    bool Visible = false;
    bool Key = false;
    bool Zoomed = false;
    bool Miniaturized = false;
    bool FullScreen = false;
    // NSWindow.titleVisibility is NSWindowTitleHidden.
    bool TitleHidden = false;
    // The number of the window on the window server, 0 without one.
    std::int64_t Number = 0;
};
// GUI thread only; a default state when the window has no NSWindow.
NativeWindowState NativeStateOf(QWindow* window);

enum class EWindowButton { Close, Minimize, Zoom };

// The traffic light on the screen; empty when the window has none or AppKit
// hides it (full screen). GUI thread only.
QRectF ScreenRectOf(QWindow* window, EWindowButton button);

// The frame of the window as the window server has it now, from any thread:
// it moves during a drag before AppKit tells the window.
std::optional<QRectF> ServerFrameOf(std::int64_t windowNumber);

// Whether this process may post events (Accessibility or PostEvent in TCC).
bool CanPostEvents();

// The size of the main display, for the log of a run.
QRectF MainDisplay();

// Full screen as the green button and the View menu do it, in or out
// (NSWindow toggleFullScreen:). GUI thread only.
void ToggleFullScreen(QWindow* window);

// The end of the window's full screen transitions, as AppKit announces them
// (NSWindowDidEnterFullScreenNotification,
// NSWindowDidExitFullScreenNotification): the style mask says full screen when
// the animation starts, and AppKit drops a request to leave that arrives during
// it, so a request waits for the notification, not for a time. GUI thread only.
class FullScreenEvents {
public:
    explicit FullScreenEvents(QWindow* window);
    ~FullScreenEvents();
    FullScreenEvents(const FullScreenEvents&) = delete;
    FullScreenEvents& operator=(const FullScreenEvents&) = delete;

    int Entered() const;
    int Left() const;

private:
    struct State;
    std::unique_ptr<State> State_;
};

// AppleActionOnDoubleClick in the domain of this process for one scope: what
// the double click on a title bar does (Maximize, Minimize, None), whatever
// System Settings say; the global domain is not touched. At the end the value
// goes from the domain of the process, which has none of its own before.
class ScopedDoubleClickAction {
public:
    explicit ScopedDoubleClickAction(const QString& action);
    ~ScopedDoubleClickAction();
    ScopedDoubleClickAction(const ScopedDoubleClickAction&) = delete;
    ScopedDoubleClickAction& operator=(const ScopedDoubleClickAction&) = delete;
};

// With ROOST_TEST_SNAPSHOTS set to a directory, saves a picture of the
// window as the window server shows it (`screencapture -l`, the title bar and
// its traffic lights included) as <test function>[-<data tag>]-<step>.png
// there; without it, does nothing. False when the picture could not be saved:
// a picture is for a person who reads a run, so callers warn, never fail on
// it. GUI thread only.
bool SaveScreenshot(QWindow* window, const QString& step);

// The mouse of the system. Each gesture runs on a thread of its own, which
// posts the events and waits there for what they did, while the GUI thread
// goes on handling events: AppKit may hold the GUI thread in a loop of its own
// for the length of a gesture (a button tracks the mouse until it is up, a
// drag of the window may too), and a gesture posted from it would wait for
// itself. GUI thread only.
class SystemMouse : public QObject {
public:
    // Counts the presses that reach Qt in `window`.
    explicit SystemMouse(QQuickWindow* window);
    ~SystemMouse() override;
    SystemMouse(const SystemMouse&) = delete;
    SystemMouse& operator=(const SystemMouse&) = delete;

    // A press that the title bar took from Qt (TitleBar::pressed): connect
    // the signal here.
    void NoteTaken() { ++Taken_; }

    int Taken() const { return Taken_; }
    int SeenByQt() const { return SeenByQt_; }

    // A left click; Qt::AltModifier holds Option during it.
    bool Click(QPointF at, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Two clicks, the second with the click count 2, as AppKit counts them,
    // posted at once; then until the window has handled both presses (Qt saw
    // them or the title bar took them).
    bool DoubleClick(QPointF at);

    // A press at `from`, the pointer moved to `to` with the button down, and
    // the release there. After the press, until the window has handled it;
    // when the title bar took it, until the window server has moved the
    // window by the whole distance (or the time is out), before the release.
    bool Drag(QPointF from, QPointF to);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Runs `gesture` on a thread of its own; false when it did not end in
    // time or said it failed.
    template <typename TGesture>
    bool Run(TGesture gesture);

    // On the thread of a gesture: until the count of handled presses is past
    // `before`.
    bool WaitForPress(int before) const;

    QQuickWindow* Window_;
    std::atomic<int> Taken_ = 0;
    std::atomic<int> SeenByQt_ = 0;
};

// The low level, any thread: one event posted to the HID event tap.
void PostMouseMove(QPointF at);
void PostMouseDown(QPointF at, int clickCount, bool option);
void PostMouseDrag(QPointF at);
void PostMouseUp(QPointF at, int clickCount, bool option);
void PostOption(bool down);

}  // namespace roost::testing
