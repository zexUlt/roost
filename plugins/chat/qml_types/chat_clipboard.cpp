#include "chat_clipboard.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>

#include <algorithm>

namespace roost::chat {

namespace {

// The longest side of a picture that goes to the backend: a photo is far
// bigger than the limit of a message after PNG, and takes long to encode;
// 2048 px is enough for a model to read.
constexpr int MAX_SIDE = 2048;

}  // namespace

bool ChatClipboard::hasImage() const {
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    return mime != nullptr && mime->hasImage() &&
           !mime->hasFormat(QStringLiteral("text/plain"));
}

void ChatClipboard::setText(const QString& text) const {
    QGuiApplication::clipboard()->setText(text);
}

QVariantMap ChatClipboard::takeImage() const {
    if (!hasImage()) {
        return {};
    }
    QImage image = QGuiApplication::clipboard()->image();
    if (std::max(image.width(), image.height()) > MAX_SIDE) {
        image = image.scaled(MAX_SIDE, MAX_SIDE, Qt::KeepAspectRatio,
                             Qt::SmoothTransformation);
    }
    QByteArray png;
    QBuffer buffer(&png);
    if (image.isNull() || !buffer.open(QIODevice::WriteOnly) ||
        !image.save(&buffer, "PNG")) {
        return {};
    }
    return {{QStringLiteral("mime"), QStringLiteral("image/png")},
            {QStringLiteral("data"), QString::fromLatin1(png.toBase64())},
            {QStringLiteral("bytes"), png.size()}};
}

}  // namespace roost::chat
