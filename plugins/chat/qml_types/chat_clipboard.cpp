#include "chat_clipboard.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>

namespace roost::chat {

bool ChatClipboard::hasImage() const {
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    return mime != nullptr && mime->hasImage() &&
           !mime->hasFormat(QStringLiteral("text/plain"));
}

QVariantMap ChatClipboard::takeImage() const {
    if (!hasImage()) {
        return {};
    }
    const QImage image = QGuiApplication::clipboard()->image();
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
