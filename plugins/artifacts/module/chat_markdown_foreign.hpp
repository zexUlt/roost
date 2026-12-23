#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>

#include "common/markdown/qml_types/chat_markdown.hpp"

namespace roost::artifacts {

// Registers ChatMarkdown, a class of the library that the plugins share, in
// module RoostArtifacts.
struct ChatMarkdownForeign {
    Q_GADGET
    QML_FOREIGN(roost::chat::ChatMarkdown)
    QML_NAMED_ELEMENT(ChatMarkdown)
    QML_SINGLETON
};

}  // namespace roost::artifacts
