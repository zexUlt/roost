#pragma once

#include <QtQml/qqmlregistration.h>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQuickItem>
#include <QWindow>

namespace roost {

// PROBE (#704): what the main window needs of the macOS title bar when its
// client area covers the bar (Qt::ExpandedClientAreaHint) and the top strip
// lies in it, a type of the module Roost.Shell. Qt has no API for any of it,
// so it talks to the NSWindow (title_bar_macos.mm); on other platforms it
// does nothing. GUI thread only.
//
// The empty part of `strip` (outside `controls`) is the title bar: a left
// press there drags the window and a double click does what System Settings
// says for a title bar. AppKit does not do it by itself, for the press goes
// to the view of Qt, and Qt's own way (QWindow::startSystemMove from QML)
// did not move the window in round 2. So a local monitor of AppKit's mouse
// events takes such a press before Qt sees it and hands it to the window as
// AppKit's own title bar would (performWindowDragWithEvent:). Presses on
// `controls` and anywhere else go to Qt as before.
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

signals:
    void stripChanged();
    void controlsChanged();

protected:
    // PROBE diagnostics (macOS): logs the presses and releases Qt gets in the
    // strip ("titlebar: qt ..."), to see that a taken press never reaches Qt
    // and that no button stays pressed after a drag.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Whether a point of the window (the coordinates of its scene) is on the
    // empty part of the strip: in it and on none of the visible controls.
    bool EmptyStripAt(QPointF point) const;
    // Whether a point of the scene is in the strip at all.
    bool InStrip(QPointF point) const;
    // The deepest item of the strip under a point of the scene, for the log.
    QQuickItem* ItemAt(QPointF point) const;
    // Starts and stops the monitor of AppKit's mouse events (macOS only).
    void Watch();
    void Unwatch();
    // Moves the event filter to the window the strip is in now (macOS only).
    void FollowWindow();

    QPointer<QQuickItem> Strip_;
    QList<QPointer<QQuickItem>> Controls_;
    QPointer<QWindow> Filtered_;
    QMetaObject::Connection WindowChanged_;
    // The monitor (an `id` of AppKit, retained), null when none; macOS only.
    [[maybe_unused]] void* Monitor_ = nullptr;
    // The monitor took the last left press of the window from Qt: its
    // release is taken too. The next left press of the window clears it, in
    // case AppKit keeps the release of a drag. macOS only.
    [[maybe_unused]] bool Took_ = false;
};
// NOLINTEND(readability-identifier-naming)

}  // namespace roost
