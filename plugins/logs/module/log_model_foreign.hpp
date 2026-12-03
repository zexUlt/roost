#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>

#include "logs/qml_types/log_model.hpp"

namespace roost::logs {

// Registers LogModel in module RoostLogs without making the library of the
// model depend on QtQml.
struct LogModelForeign {
    Q_GADGET
    QML_FOREIGN(LogModel)
    QML_NAMED_ELEMENT(LogModel)
};

}  // namespace roost::logs
