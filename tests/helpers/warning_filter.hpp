#pragma once

#include <QRegularExpression>
#include <QString>

namespace roost::testing {

// The warnings that fail a window test: every one but four of Qt's own. QTest
// matches with `message.contains(regex)`, so the pattern is a negative
// lookahead at the start of the message.
// - The font database, which the first text of a process draws with and which
//   depends on the machine's fonts. Qt appends a tail, so it is a prefix.
// - "QUnifiedTimer::stopAnimationDriver: driver is not running", the whole
//   message (a longer one is another warning). Every ListView makes a pause
//   animation (QQuickItemViewPrivate::bufferPause) and Qt stops the animation
//   driver while only pauses run. Precondition: the timer of the QML
//   animations was emptied, which queued its stop, and `startAnimationPending`
//   is already true, so the queued start of a new pause posts nothing.
//   Then QQmlAnimationTimer::stopTimer restarts the driver through
//   resumeAnimationTimer/localRestart; the pending startAnimations sees only
//   a pause and stops the driver directly with driver->stop() (no warning);
//   then the QUnifiedTimer::stopTimer queued earlier calls
//   stopAnimationDriver on the stopped driver and warns. Nothing in roost can
//   order Qt's own events (the sequence is in fail_on_warnings_test).
// - "This plugin does not support propagateSizeHints()", the whole message:
//   the window has a minimum size (its layout's), and the offscreen platform
//   of the tests has no window manager to tell it to.
// - "QBasicTimer::start: negative intervals aren't allowed; ...", the whole
//   message. Qt Quick delays the hover it sends after a frame by "the interval
//   minus the time passed", and reads the clock again after it has checked that
//   the time is less (flushFrameSynchronousEvents, qtdeclarative 6.12.1
//   src/quick/util/qquickdeliveryagent.cpp:2050-2057): on a slow machine the
//   difference is negative. Qt then takes 1 ms, and the hover is sent. roost
//   has no QBasicTimer of its own; QTimer has other messages.
inline QRegularExpression WarningFilter() {
    return QRegularExpression(
        QStringLiteral(R"(^(?!Populating font family aliases|)"
                       R"(QUnifiedTimer::stopAnimationDriver: )"
                       R"(driver is not running$|)"
                       R"(This plugin does not support )"
                       R"(propagateSizeHints\(\)$|)"
                       R"(QBasicTimer::start: negative intervals aren't )"
                       R"(allowed; the interval will be set to 1ms\.$))"));
}

}  // namespace roost::testing
