#pragma once

#include <QString>

class QTextDocument;

namespace roost::chat {

// The user state of the blocks of a document that are fenced code. It goes
// through the HTML that a TextEdit is given (`-qt-user-state`), which the
// fence of the markdown does not.
inline constexpr int CODE_BLOCK_STATE = 1;

// Marks the blocks of `document` (made of markdown) that are fenced code, for
// quoteOf on the document that its HTML makes.
void markCodeBlocks(QTextDocument& document);

// The range [start, end) of the document of a message as a Markdown quote:
// the Markdown of the range, each line behind `> ` (an empty one is `>`),
// the marked blocks as fenced code inside the quote, trailing whitespace cut.
// Empty when the range holds no text.
QString quoteOf(QTextDocument* document, int start, int end);

}  // namespace roost::chat
