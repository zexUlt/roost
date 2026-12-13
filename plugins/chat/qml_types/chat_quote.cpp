#include "chat/qml_types/chat_quote.hpp"

#include <QFont>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>

#include <algorithm>

namespace roost::chat {

namespace {

QString trimmed(QString text) {
    while (!text.isEmpty() && text.back().isSpace()) {
        text.chop(1);
    }
    return text;
}

// The fence is longer than any run of backticks in the code.
QString fenced(const QStringList& lines) {
    const QString code = lines.join('\n');
    QString fence = QStringLiteral("```");
    while (code.contains(fence)) {
        fence += '`';
    }
    return fence + '\n' + code + '\n' + fence;
}

}  // namespace

void markCodeBlocks(QTextDocument& document) {
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        if (block.blockFormat().hasProperty(QTextFormat::BlockCodeFence)) {
            block.setUserState(CODE_BLOCK_STATE);
        }
    }
}

QString quoteOf(QTextDocument* document, int start, int end) {
    if (document == nullptr) {
        return {};
    }
    // The last character of a document is the one that ends it, not text.
    const int first = std::max(0, std::min(start, end));
    const int last =
        std::min(std::max(start, end), document->characterCount() - 1);
    QStringList parts;
    // The run that is being read: the blocks of one kind in a row.
    bool code = false;
    int from = -1;
    int to = -1;
    QStringList codeLines;
    const auto flush = [&] {
        if (from < 0) {
            return;
        }
        if (code) {
            parts.append(fenced(codeLines));
        } else {
            QTextCursor cursor(document);
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            // A copy, not the live document: normalizing weight below must
            // not change how the message still on screen looks.
            QTextDocument scratch;
            QTextCursor paste(&scratch);
            paste.insertFragment(QTextDocumentFragment(cursor));
            // A weight below Bold is the theme's own font (the rows of the
            // feed are not Normal, e.g. Medium), not emphasis from the
            // agent's markdown: toMarkdown writes "**" for any weight that
            // differs from the document's generic default, which the live
            // font of the TextEdit does not match exactly (a different
            // moment of the same reactive theme, pixel-rounded). Normalizing
            // it to Normal here keeps a genuine **bold** (weight Bold, from
            // setMarkdown) and drops the false one.
            for (QTextBlock b = scratch.begin(); b.isValid(); b = b.next()) {
                for (auto it = b.begin(); !it.atEnd(); ++it) {
                    const QTextFragment fragment = it.fragment();
                    if (fragment.charFormat().fontWeight() < QFont::Bold) {
                        QTextCursor weight(&scratch);
                        weight.setPosition(fragment.position());
                        weight.setPosition(
                            fragment.position() + fragment.length(),
                            QTextCursor::KeepAnchor);
                        QTextCharFormat normal;
                        normal.setFontWeight(QFont::Normal);
                        weight.mergeCharFormat(normal);
                    }
                }
            }
            const QString markdown =
                trimmed(QTextDocumentFragment(&scratch).toMarkdown());
            if (!markdown.isEmpty()) {
                parts.append(markdown);
            }
        }
        from = -1;
        codeLines.clear();
    };
    for (QTextBlock block = document->findBlock(first);
         block.isValid() && block.position() < last; block = block.next()) {
        const int blockFrom = std::max(first, block.position());
        const int blockTo =
            std::min(last, block.position() + block.length() - 1);
        const bool isCode = block.userState() == CODE_BLOCK_STATE;
        if (from >= 0 && isCode != code) {
            flush();
        }
        if (from < 0) {
            code = isCode;
            from = blockFrom;
        }
        to = blockTo;
        if (code) {
            codeLines.append(block.text().mid(blockFrom - block.position(),
                                              blockTo - blockFrom));
        }
    }
    flush();
    if (parts.isEmpty()) {
        return {};
    }
    QStringList lines = parts.join(QStringLiteral("\n\n")).split('\n');
    for (QString& line : lines) {
        line = line.isEmpty() ? QStringLiteral(">") : "> " + line;
    }
    return lines.join('\n');
}

}  // namespace roost::chat
