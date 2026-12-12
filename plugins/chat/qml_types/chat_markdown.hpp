#pragma once

#include <QtQml/qqmlregistration.h>
#include <QFont>
#include <QObject>
#include <QString>

namespace roost::chat {

// The markdown of the assistant as HTML for Text.RichText, with no way to a
// fetch: the parser takes no raw HTML (MarkdownNoHTML) and every picture, in
// any form of markdown, is cut out of the document. The window would otherwise
// load the address of a picture that an agent wrote.
class ChatMarkdown : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit ChatMarkdown(QObject* parent = nullptr) : QObject(parent) {}

    // `font` is the font of the text, `codeFont` that of code.
    Q_INVOKABLE QString html(const QString& markdown, const QFont& font,
                             const QFont& codeFont) const;
};

}  // namespace roost::chat
