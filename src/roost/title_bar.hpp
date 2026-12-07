#pragma once

#include <QtQml/qqmlregistration.h>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QWindow>

namespace roost {

// Where a point of the window lies in the top strip, as TitleBar decides it.
enum class StripPart {
    Outside,       // not in the strip
    Empty,         // in the strip, on no control and no window button: the bar
    Control,       // on a control of the strip (the field, a button)
    WindowButton,  // on a traffic light, which AppKit handles itself
};

// The part of the strip a point lies on; all rectangles in one coordinate
// space (the scene of the window). A window button wins over a control, a
// control over the empty part.
StripPart StripPartAt(const QRectF& strip, const QList<QRectF>& controls,
                      const QList<QRectF>& windowButtons, QPointF point);

// What the main window needs of the macOS title bar when its client area
// covers the bar (Qt::ExpandedClientAreaHint) and the top strip lies in it, a
// type of the module Roost.Shell. Qt has no API for any of it, so it talks to
// the NSWindow (title_bar_macos.mm); on other platforms, and under any Qt
// platform but cocoa (the tests run offscreen), it does nothing. GUI thread
// only.
//
// The empty part of `strip` (outside `controls` and the traffic lights) is the
// title bar: a left press there drags the window and a double click does what
// System Settings says for a title bar. AppKit does not do it by itself, for
// the press goes to the view of Qt, and Qt's own way (QWindow::startSystemMove)
// moves nothing. So a local monitor of AppKit's mouse events takes such a press
// before Qt sees it and hands it to the window as AppKit's own title bar would
// (performWindowDragWithEvent:). Presses on `controls`, on the traffic lights
// and anywhere else go on as before. Qt does not see a taken press, so an open
// popup does not close on it: `pressed` is emitted for each one, for the window
// to do what a press outside does.
//
// The names of the methods are QML's (camelCase), as in src/qml_api.
// NOLINTBEGIN(readability-identifier-naming)
class TitleBar : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // The top strip of the window that lies in the title bar, null for none
    // (then no press is taken).
    Q_PROPERTY(QQuickItem* strip READ strip WRITE setStrip NOTIFY stripChanged)
    // The items in the strip that take their own presses (the field, the
    // buttons): a press on one of them, while it is visible, goes to Qt.
    Q_PROPERTY(QList<QQuickItem*> controls READ controls WRITE setControls
                   NOTIFY controlsChanged)

public:
    explicit TitleBar(QObject* parent = nullptr);
    ~TitleBar() override;
    TitleBar(const TitleBar&) = delete;
    TitleBar& operator=(const TitleBar&) = delete;

    QQuickItem* strip() const;
    void setStrip(QQuickItem* strip);
    QList<QQuickItem*> controls() const;
    void setControls(const QList<QQuickItem*>& controls);

    // Hides the text of the title in the bar (NSWindow.titleVisibility); the
    // title stays the window's name in the Window menu and the switcher. Does
    // nothing before the window has its native window.
    Q_INVOKABLE void hideTitle(QWindow* window) const;

    // The right edge of the zoom button (the last of the traffic lights) from
    // the left edge of the window, in the window's units; 0 when it is not
    // known (no native window yet, the bar not laid out, not macOS).
    Q_INVOKABLE qreal buttonsRight(QWindow* window) const;

    // The part of the strip a point of the scene lies on: the strip and the
    // visible controls as they are now, the traffic lights given by their
    // rectangles in the same space.
    StripPart PartAt(QPointF point, const QList<QRectF>& windowButtons) const;

signals:
    void stripChanged();
    void controlsChanged();
    // A left press on the empty part of the strip was taken from Qt (a drag
    // or a double click started): Qt never sees it.
    void pressed();

private:
    // Starts and stops the monitor of AppKit's mouse events (macOS only).
    void Watch();
    void Unwatch();

    QPointer<QQuickItem> Strip_;
    QList<QPointer<QQuickItem>> Controls_;
    // The monitor (an `id` of AppKit, retained), null when none; macOS only.
    [[maybe_unused]] void* Monitor_ = nullptr;
    // The monitor took the last left press of the window from Qt: its
    // release is taken too. The next left press of the window clears it, in
    // case AppKit keeps the release of a drag. macOS only.
    [[maybe_unused]] bool Took_ = false;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace roost
