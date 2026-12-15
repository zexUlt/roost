#pragma once

#include <QString>
#include <QtGlobal>

class QTextDocument;

namespace roost::chat {

// Marks the blocks of `document` (made of markdown) that are fenced code, for
// quoteOf on the document that its HTML makes. The mark is the user state of
// the block (`-qt-user-state` goes through the HTML, the fence and its
// language do not): 0 is not code, else 1 + the index of the language of the
// fence. Two fences in a row stay two when their languages differ; with the
// same language (or none) they read as one.
void markCodeBlocks(QTextDocument& document);

// The language of the fence that a block marked by markCodeBlocks has, from the
// state of the block.
QString languageOfState(int state);

// The step of the grid of a card, a third of its padding (4 at 12): the gap
// between the header and the code, and, twice, between the card and the prose
// around it.
inline qreal codeGap(qreal padding) { return padding / 3; }

// The room above the code of a fence: `padding`, the `header` (the height of
// the line of the language and Copy) and a gap under it; a fence with no
// language has no line of its own, only room for Copy in the corner.
qreal codeTopMargin(const QString& language, qreal padding, qreal header);

// Leaves room around the marked code of `document`: `padding` at the sides and
// below, codeTopMargin above, and two gaps from the prose outside the block.
// For the card that the caller draws over it.
void reserveCodeChrome(QTextDocument& document, qreal padding, qreal header);

// The range [start, end) of the document of a message as a Markdown quote:
// the Markdown of the range, each line behind `> ` (an empty one is `>`),
// the marked blocks as fenced code inside the quote, trailing whitespace cut.
// Empty when the range holds no text.
QString quoteOf(QTextDocument* document, int start, int end);

}  // namespace roost::chat
