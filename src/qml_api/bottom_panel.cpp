#include "qml_api/bottom_panel.hpp"

#include <QtLogging>

namespace roost {

BottomPanel::BottomPanel(QObject* parent) : QObject(parent) {}

void BottomPanel::Set(const QString& id) {
    if (Current_ == id) {
        return;
    }
    Current_ = id;
    emit currentChanged();
}

void BottomPanel::open(const QString& id) {
    if (id.isEmpty() || !Preparer_ || !Preparer_(id)) {
        qWarning("roost: Roost.bottomPanel.open: no bottom panel \"%s\"",
                 qPrintable(id));
        return;
    }
    Set(id);
}

void BottomPanel::close() { Set({}); }

void BottomPanel::toggle(const QString& id) {
    if (!id.isEmpty() && id == Current_) {
        close();
    } else {
        open(id);
    }
}

}  // namespace roost
