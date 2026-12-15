#include "chat/qml_types/chat_markdown.hpp"

#include <QQuickTextDocument>

#include "chat/qml_types/chat_quote.hpp"
#include "chat/qml_types/chat_segments.hpp"

namespace roost::chat {

ChatMarkdown::ChatMarkdown(QObject* parent) : QObject(parent) {
    connect(&Highlighter_, &AsyncHighlighter::Done, this,
            &ChatMarkdown::revisionChanged);
}

QString ChatMarkdown::quote(QQuickTextDocument* document, int start,
                            int end) const {
    return quoteOf(document == nullptr ? nullptr : document->textDocument(),
                   start, end);
}

QVariantList ChatMarkdown::segments(const QString& markdown, const QFont& font,
                                    const QFont& codeFont,
                                    const QVariantMap& colors) {
    QVariantList list;
    for (const MarkdownSegment& segment :
         segmentsOf(markdown, font, codeFont, colors, Highlighter_)) {
        list.append(QVariantMap{{"code", segment.IsCode},
                                {"html", segment.Html},
                                {"language", segment.Language},
                                {"text", segment.Code}});
    }
    return list;
}

}  // namespace roost::chat
