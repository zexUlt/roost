#pragma once

#include <QtQml/qqmlregistration.h>
#include <QFont>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include "chat/highlight/code_highlighter.hpp"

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

    // `font` is the font of the text, `codeFont` that of code. `colors` are
    // the colours of the code of a fence that names a language, by the keys
    // comment, keyword, string, number, deleted and inserted; a key that is
    // missing leaves that kind uncoloured.
    Q_INVOKABLE QString html(const QString& markdown, const QFont& font,
                             const QFont& codeFont,
                             const QVariantMap& colors) const;

private:
    // Made at the first fence with a language and kept: the engine and the
    // cache of what it coloured live as long as the QML engine.
    mutable CodeHighlighter Highlighter_;
};

}  // namespace roost::chat
