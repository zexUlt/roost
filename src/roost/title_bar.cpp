#include "roost/title_bar.hpp"

namespace roost {

TitleBar::TitleBar(QObject* parent) : QObject(parent) {}

TitleBar::~TitleBar() {
    QObject::disconnect(WindowChanged_);
    Unwatch();
}

QQuickItem* TitleBar::strip() const { return Strip_; }

void TitleBar::setStrip(QQuickItem* strip) {
    if (Strip_ == strip) {
        return;
    }
    QObject::disconnect(WindowChanged_);
    Strip_ = strip;
    if (strip != nullptr) {
        WindowChanged_ = connect(strip, &QQuickItem::windowChanged, this,
                                 [this] { FollowWindow(); });
        Watch();
    } else {
        Unwatch();
    }
    FollowWindow();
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

bool TitleBar::InStrip(QPointF point) const {
    return Strip_ != nullptr && Strip_->isVisible() &&
           Strip_->contains(Strip_->mapFromScene(point));
}

bool TitleBar::EmptyStripAt(QPointF point) const {
    if (!InStrip(point)) {
        return false;
    }
    for (const QPointer<QQuickItem>& control : Controls_) {
        if (control != nullptr && control->isVisible() &&
            control->contains(control->mapFromScene(point))) {
            return false;
        }
    }
    return true;
}

QQuickItem* TitleBar::ItemAt(QPointF point) const {
    QQuickItem* item = Strip_;
    while (item != nullptr) {
        const QPointF local = item->mapFromScene(point);
        QQuickItem* child = item->childAt(local.x(), local.y());
        if (child == nullptr) {
            break;
        }
        item = child;
    }
    return item;
}

// The macOS bodies are in title_bar_macos.mm.
#ifndef Q_OS_MACOS
void TitleBar::hideTitle(QWindow* /*window*/) const {}

qreal TitleBar::buttonsRight(QWindow* /*window*/) const { return 0; }

bool TitleBar::eventFilter(QObject* watched, QEvent* event) {
    return QObject::eventFilter(watched, event);
}

void TitleBar::Watch() {}

void TitleBar::Unwatch() {}

void TitleBar::FollowWindow() {}
#endif

}  // namespace roost
