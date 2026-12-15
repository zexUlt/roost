#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace roost::chat {

// The picture of the system clipboard for the input of the chat. The panel
// keeps it in memory and hands it to the backend, which is the only one that
// writes a file (design.md §7, "Chat Claude").
class ChatClipboard : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit ChatClipboard(QObject* parent = nullptr) : QObject(parent) {}

    // A picture is on the clipboard and no plain text with it: a copied range
    // of cells or a page has both, and then the text is what the person means.
    Q_INVOKABLE bool hasImage() const;
    // {mime: "image/png", data: base64, bytes: the size of the PNG}; empty
    // when there is no picture or it cannot be encoded. A side over 2048 px is
    // scaled down to it first.
    Q_INVOKABLE QVariantMap takeImage() const;
    // `text` as plain text on the system clipboard (Copy of a block of code).
    Q_INVOKABLE void setText(const QString& text) const;
};

}  // namespace roost::chat
