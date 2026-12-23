#include "helpers/gui_window.hpp"

#include <QCursor>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>
#include <QTextStream>

#include <chrono>
#include <memory>
#include <thread>

namespace roost::testing {

namespace {

// The limit of a wait, not a guess of its length (.claude/rules/tests.md).
constexpr int GESTURE_TIMEOUT_MS = 10000;
// Between two looks at a state another thread or process changes, inside a
// wait with a deadline.
constexpr std::chrono::milliseconds POLL_STEP{10};
// The moves of a drag between the press and the release.
constexpr int DRAG_STEPS = 10;

// Until `ready` or the time is out; on the thread of a gesture.
template <typename TPredicate>
bool WaitUntil(TPredicate ready) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(GESTURE_TIMEOUT_MS);
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(POLL_STEP);
    }
    return true;
}

bool Near(QPointF a, QPointF b) { return (a - b).manhattanLength() < 1.0; }

}  // namespace

bool GuiTestsWanted() {
    return qEnvironmentVariable(GUI_TESTS_VARIABLE) == QLatin1String("1");
}

int SkipGuiTest() {
    QTextStream(stdout) << "GUI test skipped: it opens a window and moves the "
                           "mouse of the system; set "
                        << GUI_TESTS_VARIABLE << "=1 to run it (CI does)\n";
    return GUI_TEST_SKIPPED;
}

QRectF ScreenRectOf(const QQuickItem* item) {
    const QPointF topLeft = item->mapToGlobal(QPointF(0, 0));
    return {topLeft, QSizeF(item->width(), item->height())};
}

bool SaveScreenshot(QWindow* window, const QString& step) {
    const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
    if (directory.isEmpty()) {
        return true;
    }
    if (!QDir().mkpath(directory)) {
        return false;
    }
    // After a frame drawn once the caller had made the window the way it
    // should look.
    if (auto* quick = qobject_cast<QQuickWindow*>(window);
        quick != nullptr && quick->isVisible()) {
        QSignalSpy swapped(quick, &QQuickWindow::frameSwapped);
        quick->update();
        if (!swapped.wait(GESTURE_TIMEOUT_MS) && swapped.isEmpty()) {
            return false;
        }
    }
    const std::int64_t number = NativeStateOf(window).Number;
    if (number == 0) {
        return false;
    }
    // The rows of a data-driven case have a picture each.
    QString name = QString::fromLatin1(QTest::currentTestFunction());
    if (const char* tag = QTest::currentDataTag();
        tag != nullptr && *tag != '\0') {
        name += QLatin1Char('-') + QString::fromLatin1(tag);
    }
    name += QLatin1Char('-') + step;
    name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")),
                 QStringLiteral("-"));
    const QString path =
        QDir(directory).filePath(name + QStringLiteral(".png"));
    // -x: no sound, -o: no shadow, -l: the window by its number.
    QProcess capture;
    capture.start(QStringLiteral("/usr/sbin/screencapture"),
                  {QStringLiteral("-x"), QStringLiteral("-o"),
                   QStringLiteral("-l"), QString::number(number), path});
    return capture.waitForFinished(GESTURE_TIMEOUT_MS) &&
           capture.exitStatus() == QProcess::NormalExit &&
           capture.exitCode() == 0 && QFileInfo::exists(path);
}

bool MovePointerAway() {
    const QRectF display = MainDisplay();
    const QPointF at(display.right() - 10, display.center().y());
    PostMouseMove(at);
    return QTest::qWaitFor([at] { return Near(QCursor::pos(), at); },
                           GESTURE_TIMEOUT_MS);
}

SystemMouse::SystemMouse(QQuickWindow* window) : Window_(window) {
    Window_->installEventFilter(this);
}

SystemMouse::~SystemMouse() {
    if (Window_ != nullptr) {
        Window_->removeEventFilter(this);
    }
}

bool SystemMouse::eventFilter(QObject* watched, QEvent* event) {
    if (watched == Window_ && (event->type() == QEvent::MouseButtonPress ||
                               event->type() == QEvent::MouseButtonDblClick)) {
        ++SeenByQt_;
    }
    return QObject::eventFilter(watched, event);
}

template <typename TGesture>
bool SystemMouse::Run(TGesture gesture) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto succeeded = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([gesture, done, succeeded] {
        succeeded->store(gesture());
        done->store(true);
    });
    // Each wait of a gesture has its own deadline, so the thread ends; this
    // one only keeps the GUI thread handling events meanwhile.
    constexpr int waitsOfAGesture = 4;
    const bool ended = QTest::qWaitFor([&done] { return done->load(); },
                                       waitsOfAGesture * GESTURE_TIMEOUT_MS);
    thread.join();
    return ended && succeeded->load();
}

bool SystemMouse::WaitForPress(int before) const {
    return WaitUntil([this, before] { return Taken_ + SeenByQt_ > before; });
}

bool SystemMouse::Click(QPointF at, Qt::KeyboardModifiers modifiers) {
    const bool option = modifiers.testFlag(Qt::AltModifier);
    return Run([at, option] {
        if (option) {
            PostOption(true);
        }
        PostMouseMove(at);
        PostMouseDown(at, 1, option);
        PostMouseUp(at, 1, option);
        if (option) {
            PostOption(false);
        }
        return true;
    });
}

bool SystemMouse::DoubleClick(QPointF at) {
    const int before = Taken_ + SeenByQt_;
    // One after the other with no wait, as a hand clicks: the window server
    // may count the clicks itself, by its interval of a double click, and a
    // wait for the window between them would make two single clicks of them
    // on a slow machine.
    return Run([this, at, before] {
        PostMouseMove(at);
        PostMouseDown(at, 1, false);
        PostMouseUp(at, 1, false);
        PostMouseDown(at, 2, false);
        PostMouseUp(at, 2, false);
        return WaitForPress(before + 1);
    });
}

bool SystemMouse::Drag(QPointF from, QPointF to) {
    const std::int64_t number = NativeStateOf(Window_).Number;
    const std::optional<QRectF> start = ServerFrameOf(number);
    const int before = Taken_ + SeenByQt_;
    const int takenBefore = Taken_;
    return Run([this, from, to, number, start, before, takenBefore] {
        PostMouseMove(from);
        PostMouseDown(from, 1, false);
        const bool handled = WaitForPress(before);
        for (int step = 1; step <= DRAG_STEPS; ++step) {
            PostMouseDrag(from + (to - from) * step / DRAG_STEPS);
        }
        // A press the title bar took drags the window: the release waits
        // until the window server has it where the pointer is. The window
        // stays where it is when the drag does not work, and the test says
        // so; the wait only keeps the release from cutting the drag short.
        if (handled && Taken_ > takenBefore && start.has_value()) {
            const QPointF expected = start->topLeft() + (to - from);
            WaitUntil([&] {
                const std::optional<QRectF> frame = ServerFrameOf(number);
                return frame.has_value() && Near(frame->topLeft(), expected);
            });
        }
        PostMouseUp(to, 1, false);
        return handled;
    });
}

}  // namespace roost::testing
