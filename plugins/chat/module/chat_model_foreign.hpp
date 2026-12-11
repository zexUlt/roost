#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>

#include "chat/qml_types/chat_model.hpp"

namespace roost::chat {

// Registers ChatModel in module RoostChat without making the library of the
// model depend on QtQml.
struct ChatModelForeign {
    Q_GADGET
    QML_FOREIGN(ChatModel)
    QML_NAMED_ELEMENT(ChatModel)
};

}  // namespace roost::chat
