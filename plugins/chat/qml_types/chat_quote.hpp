#pragma once

#include <QString>

class QTextDocument;

namespace roost::chat {

// Marks the blocks of `document` (made of markdown) that are fenced code, for
// quoteOf on the document that its HTML makes. The mark is the user state of
// the block (`-qt-user-state` goes through the HTML, the fence and its
// language do not): 0 is not code, else 1 + the index of the language of the
// fence. Two fences in a row stay two when their languages differ; with the
// same language (or none) they read as one.
void markCodeBlocks(QTextDocument& document);

// The range [start, end) of the document of a message as a Markdown quote:
// the Markdown of the range, each line behind `> ` (an empty one is `>`),
// the marked blocks as fenced code inside the quote, trailing whitespace cut.
// Empty when the range holds no text.
QString quoteOf(QTextDocument* document, int start, int end);

}  // namespace roost::chat
