// Tab reaches only text controls, as on a Mac with Full Keyboard Access off
// (the offscreen platform reaches every control). A dialog whose buttons are
// not chained with `KeyNavigation` cannot be walked by Tab under it (issue
// 736). The value is restored with the object.

#pragma once

#include <QGuiApplication>
#include <QStyleHints>

namespace roost::testing {

class ScopedTabFocusTextControls {
public:
    ScopedTabFocusTextControls()
        : Before_(QGuiApplication::styleHints()->tabFocusBehavior()) {
        QGuiApplication::styleHints()->setTabFocusBehavior(
            Qt::TabFocusTextControls);
    }
    ~ScopedTabFocusTextControls() {
        QGuiApplication::styleHints()->setTabFocusBehavior(Before_);
    }
    ScopedTabFocusTextControls(const ScopedTabFocusTextControls&) = delete;
    ScopedTabFocusTextControls& operator=(const ScopedTabFocusTextControls&) =
        delete;

private:
    Qt::TabFocusBehavior Before_;
};

}  // namespace roost::testing
