#include "roost/title_bar.hpp"

namespace roost {

StripPart StripPartAt(const QRectF& strip, const QList<QRectF>& controls,
                      const QList<QRectF>& windowButtons, QPointF point) {
    if (!strip.contains(point)) {
        return StripPart::Outside;
    }
    // MUTATION: the traffic lights and the controls are not looked at.
    if (strip.contains(point)) {
        return StripPart::Empty;
    }
    for (const QRectF& button : windowButtons) {
        if (button.contains(point)) {
            return StripPart::WindowButton;
        }
    }
    for (const QRectF& control : controls) {
        if (control.contains(point)) {
            return StripPart::Control;
        }
    }
    return StripPart::Empty;
}

TitleBar::TitleBar(QObject* parent) : QObject(parent) {}

TitleBar::~TitleBar() { Unwatch(); }

QQuickItem* TitleBar::strip() const { return Strip_; }

void TitleBar::setStrip(QQuickItem* strip) {
    if (Strip_ == strip) {
        return;
    }
    Strip_ = strip;
    if (strip != nullptr) {
        Watch();
    } else {
        Unwatch();
    }
    emit stripChanged();
}

QList<QQuickItem*> TitleBar::controls() const {
    QList<QQuickItem*> items;
    for (const QPointer<QQuickItem>& control : Controls_) {
        if (control != nullptr) {
            items.append(control);
        }
    }
    return items;
}

void TitleBar::setControls(const QList<QQuickItem*>& controls) {
    Controls_.clear();
    for (QQuickItem* control : controls) {
        Controls_.append(control);
    }
    emit controlsChanged();
}

namespace {

QRectF SceneRectOf(const QQuickItem* item) {
    return item->mapRectToScene(item->boundingRect());
}

}  // namespace

StripPart TitleBar::PartAt(QPointF point,
                           const QList<QRectF>& windowButtons) const {
    if (Strip_ == nullptr || !Strip_->isVisible()) {
        return StripPart::Outside;
    }
    QList<QRectF> controls;
    for (const QPointer<QQuickItem>& control : Controls_) {
        if (control != nullptr && control->isVisible()) {
            controls.append(SceneRectOf(control));
        }
    }
    return StripPartAt(SceneRectOf(Strip_), controls, windowButtons, point);
}

// The macOS bodies are in title_bar_macos.mm.
#ifndef Q_OS_MACOS
void TitleBar::hideTitle(QWindow* /*window*/) const {}

qreal TitleBar::buttonsRight(QWindow* /*window*/) const { return 0; }

void TitleBar::Watch() {}

void TitleBar::Unwatch() {}
#endif

}  // namespace roost
