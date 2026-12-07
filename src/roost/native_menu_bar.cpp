#include "roost/native_menu_bar.hpp"

#include <QGuiApplication>

namespace roost {

NativeMenuBar::NativeMenuBar(QObject* parent) : QObject(parent) {
    if (IsCocoa()) {
        native_menu::HideFullScreenItem();
    }
}

bool NativeMenuBar::IsCocoa() {
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
}

void NativeMenuBar::adoptWindowsMenu(const QString& title) const {
    if (IsCocoa()) {
        native_menu::AdoptWindowsMenu(title);
    }
}

void NativeMenuBar::bringAllToFront() const {
    if (IsCocoa()) {
        native_menu::BringAllToFront();
    }
}

void NativeMenuBar::minimize() const {
    if (IsCocoa()) {
        native_menu::Minimize();
    }
}

void NativeMenuBar::zoom() const {
    if (IsCocoa()) {
        native_menu::Zoom();
    }
}

}  // namespace roost
