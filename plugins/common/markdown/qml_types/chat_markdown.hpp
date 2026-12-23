#pragma once

#include <QFont>
#include <QObject>
#include <QQuickTextDocument>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include "common/markdown/highlight/code_highlighter.hpp"

namespace roost::chat {

// The markdown of the assistant as HTML for Text.RichText, with no way to a
// fetch: the parser takes no raw HTML (MarkdownNoHTML) and every picture, in
// any form of markdown, is cut out of the document. The window would otherwise
// load the address of a picture that an agent wrote. The viewer of a file may
// keep the local pictures with a relative address (`options` of
// `html`); they may lie in any folder, also above that of the file. A QML
// module registers it with QML_FOREIGN.
class ChatMarkdown : public QObject {
    Q_OBJECT
    // Grows once when the queue of the colours of code has run empty and
    // there is news (a block was coloured, or a job was dropped for room). A
    // binding that calls `html` reads it, and is run again.
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    explicit ChatMarkdown(QObject* parent = nullptr);

    int revision() const { return Highlighter_.Revision(); }

    // `font` is the font of the text, `codeFont` that of code. `colors` are
    // the colours of the code of a fence that names a language, by the keys
    // comment, keyword, string, number, deleted and inserted; a key that is
    // missing leaves that kind uncoloured. `link` is the colour of links.
    // Returns at once: a block of code that has not been coloured yet is in the
    // text with no colour, and when it is done `revision` grows and the caller
    // asks again.
    // `padding` is the room around a block of code (the card is drawn by the
    // caller over it), `labelHeight` that of the line with its language and
    // Copy, which a block with a language has above its code.
    // `options` is for the viewer of a file; empty is the chat. `baseDir`: the
    // folder of the file; a picture whose relative address, resolved from it,
    // is a regular file stays (`../` included), no wider than the document
    // (less in a list). Every other picture (a scheme, `//host`, an absolute
    // path, no file) is cut and its alt text, else the file name, is shown in
    // the colour `muted`. `headingFont` is the font of a level 1 heading,
    // `subheadingFont` of the ones below, and the key `heading` of `colors`
    // their colour. `tableMargin` is the room above and below a table.
    Q_INVOKABLE QString html(const QString& markdown, const QFont& font,
                             const QFont& codeFont, const QVariantMap& colors,
                             qreal padding, qreal labelHeight,
                             const QVariantMap& options = {});

    // The indent of one level of a list in the document of a TextEdit; Qt's
    // own is 40. It is not a part of the HTML.
    Q_INVOKABLE void setIndentWidth(QQuickTextDocument* document,
                                    qreal width) const;

    // The blocks of code of the document of a message, each {language, code,
    // x, y, width, height}: the language and the lines as the agent wrote them,
    // and the card (the lines with the padding and the header that `html` left
    // around them) in the coordinates of the document. A card may reach out of
    // the document (y < 0, or past its height), where a layout drops the margin
    // of the first or the last block. `text`, the width of the TextEdit and the
    // size of the content are only what makes a binding that passes them run
    // again when the message or its layout changes (a narrower TextEdit may
    // leave the size of a short message as it was).
    Q_INVOKABLE QVariantList codeBlocks(QQuickTextDocument* document,
                                        const QString& text, qreal itemWidth,
                                        qreal width, qreal height,
                                        qreal padding, qreal labelHeight) const;

    // The range [start, end) of a message as a Markdown quote ("> " lines,
    // code kept as fences); `document` is the textDocument of its TextEdit.
    // Empty when there is nothing in the range. The document must come from
    // html() of the same QML module: each plugin library numbers the code
    // languages itself.
    Q_INVOKABLE QString quote(QQuickTextDocument* document, int start,
                              int end) const;

signals:
    void revisionChanged();

private:
    // Its thread starts at the first fence with a language; the engine and
    // the cache of what it coloured live as long as the QML engine.
    AsyncHighlighter Highlighter_;
};

}  // namespace roost::chat
