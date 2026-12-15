#pragma once

#include <QFont>
#include <QString>
#include <QVariantMap>

#include <vector>

#include "chat/highlight/code_highlighter.hpp"

namespace roost::chat {

// One part of an assistant message, in order: a run of prose, or one fenced
// block of code.
struct MarkdownSegment {
    bool IsCode = false;
    // The HTML for a TextEdit. Prose: paragraphs, lists, links. Code: the
    // lines of the block, coloured when the language has a grammar and the
    // colours are in; no background and no margin, the panel draws the block.
    QString Html;
    // Code only: the first word of the info string, as written ("cpp"), or
    // empty.
    QString Language;
    // Code only: the lines of the block as they are, with no markup, joined by
    // "\n". This is what Copy puts on the clipboard.
    QString Code;
};

// The segments of `markdown` (raw HTML off in the parser, pictures cut out,
// links in colors["link"], code in the colours that `highlighter` has done;
// the keys of `colors` are those of ChatMarkdown::segments). An unclosed fence
// (a message that is still streaming) is a code segment up to the end. A
// prose run of blank lines only is not a segment.
std::vector<MarkdownSegment> segmentsOf(const QString& markdown,
                                        const QFont& font,
                                        const QFont& codeFont,
                                        const QVariantMap& colors,
                                        AsyncHighlighter& highlighter);

}  // namespace roost::chat
