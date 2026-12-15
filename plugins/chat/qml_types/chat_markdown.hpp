#pragma once

#include <QtQml/qqmlregistration.h>
#include <QFont>
#include <QObject>
#include <QQuickTextDocument>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include "chat/highlight/code_highlighter.hpp"

namespace roost::chat {

// The markdown of the assistant as the parts that the panel lays out, with no
// way to a fetch: the parser takes no raw HTML (MarkdownNoHTML) and every
// picture, in any form of markdown, is cut out of the document. The window
// would otherwise load the address of a picture that an agent wrote.
class ChatMarkdown : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // Grows once when the queue of the colours of code has run empty and
    // there is news (a block was coloured, or a job was dropped for room). A
    // binding that calls `segments` reads it, and is run again.
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    explicit ChatMarkdown(QObject* parent = nullptr);

    int revision() const { return Highlighter_.Revision(); }

    // The message as a list of parts in order, each a map: `code` (false for
    // prose, true for a fenced block), `html` (for a TextEdit), and for code
    // `language` (as written, or "") and `text` (the lines of the block with
    // no markup: what Copy puts on the clipboard). `font` is the font of the
    // text, `codeFont` that of code. `colors` are the colours of the code of a
    // fence that names a language, by the keys comment, keyword, string,
    // number, deleted and inserted; a key that is missing leaves that kind
    // uncoloured. `link` is the colour of links. Returns at once: a block of
    // code that has not been coloured yet is in the text with no colour, and
    // when it is done `revision` grows and the caller asks again.
    Q_INVOKABLE QVariantList segments(const QString& markdown,
                                      const QFont& font, const QFont& codeFont,
                                      const QVariantMap& colors);

    // The range [start, end) of a message as a Markdown quote ("> " lines,
    // code kept as fences); `document` is the textDocument of its TextEdit.
    // Empty when there is nothing in the range.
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
