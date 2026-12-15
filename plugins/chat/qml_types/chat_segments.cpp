#include "chat/qml_types/chat_segments.hpp"

#include <QFontInfo>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>

#include "chat/qml_types/chat_quote.hpp"

#include <utility>

namespace roost::chat {

namespace {

bool isFence(const QTextBlock& block) {
    return block.blockFormat().hasProperty(QTextFormat::BlockCodeFence);
}

QString languageOf(const QTextBlock& block) {
    return block.blockFormat()
        .stringProperty(QTextFormat::BlockCodeLanguage)
        .trimmed();
}

// The document of the whole message, with the fonts, links and colours done
// and the pictures cut.
void prepare(QTextDocument& document, const QString& markdown,
             const QFont& font, const QFont& codeFont,
             const QVariantMap& colors, AsyncHighlighter& highlighter) {
    document.setDefaultFont(font);
    document.setMarkdown(markdown, QTextDocument::MarkdownFeatures(
                                       QTextDocument::MarkdownDialectGitHub) |
                                       QTextDocument::MarkdownNoHTML);
    // Back to front, so that a cut does not move the ones before it.
    std::vector<std::pair<int, int>> images;
    std::vector<std::pair<int, int>> codes;
    std::vector<std::pair<int, int>> links;
    // The markdown names the family `monospace`, which a system may not have:
    // the code font of the caller is put in its place.
    QTextCursor cursor(&document);
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            const QTextCharFormat format = fragment.charFormat();
            if (format.isAnchor()) {
                links.emplace_back(fragment.position(), fragment.length());
            }
            if (format.isImageFormat()) {
                images.emplace_back(fragment.position(), fragment.length());
            } else if (format.fontFamilies().toStringList().contains(
                           "monospace")) {
                codes.emplace_back(fragment.position(), fragment.length());
            }
        }
    }
    // The family that the font matches, as its own `family` may be a hint.
    QTextCharFormat code;
    code.setFontFamilies({QFontInfo(codeFont).family()});
    for (const auto& [position, length] : codes) {
        cursor.setPosition(position);
        cursor.setPosition(position + length, QTextCursor::KeepAnchor);
        cursor.mergeCharFormat(code);
    }
    // TextEdit has no linkColor, as Text has: the colour is in the document.
    if (colors.value("link").value<QColor>().isValid()) {
        QTextCharFormat link;
        link.setForeground(colors.value("link").value<QColor>());
        for (const auto& [position, length] : links) {
            cursor.setPosition(position);
            cursor.setPosition(position + length, QTextCursor::KeepAnchor);
            cursor.mergeCharFormat(link);
        }
    }
    CodePalette palette;
    palette[static_cast<size_t>(ETokenKind::Comment)] =
        colors.value("comment").value<QColor>();
    palette[static_cast<size_t>(ETokenKind::Keyword)] =
        colors.value("keyword").value<QColor>();
    palette[static_cast<size_t>(ETokenKind::String)] =
        colors.value("string").value<QColor>();
    palette[static_cast<size_t>(ETokenKind::Number)] =
        colors.value("number").value<QColor>();
    palette[static_cast<size_t>(ETokenKind::Deleted)] =
        colors.value("deleted").value<QColor>();
    palette[static_cast<size_t>(ETokenKind::Inserted)] =
        colors.value("inserted").value<QColor>();
    HighlightCodeBlocks(document, markdown, highlighter, palette);
    for (auto it = images.rbegin(); it != images.rend(); ++it) {
        cursor.setPosition(it->first);
        cursor.setPosition(it->first + it->second, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    }
}

}  // namespace

std::vector<MarkdownSegment> segmentsOf(const QString& markdown,
                                        const QFont& font,
                                        const QFont& codeFont,
                                        const QVariantMap& colors,
                                        AsyncHighlighter& highlighter) {
    QTextDocument document;
    prepare(document, markdown, font, codeFont, colors, highlighter);
    // The document does not tell where one fence ends and the next one
    // begins; the fences of the text do. Empty when they do not add up: the
    // blocks are then split by the language alone.
    const std::vector<bool> starts = FenceStarts(document, markdown);

    std::vector<MarkdownSegment> segments;
    const auto addSegment = [&](const QTextBlock& first,
                                const QTextBlock& last) {
        QTextCursor range(&document);
        range.setPosition(first.position());
        range.setPosition(last.position() + last.length() - 1,
                          QTextCursor::KeepAnchor);
        QTextDocument part;
        part.setDefaultFont(font);
        QTextCursor(&part).insertFragment(QTextDocumentFragment(range));
        MarkdownSegment segment;
        segment.IsCode = isFence(first);
        if (segment.IsCode) {
            segment.Language = languageOf(first);
            QStringList lines;
            for (QTextBlock b = first; b.isValid(); b = b.next()) {
                lines.append(b.text());
                if (b == last) {
                    break;
                }
            }
            segment.Code = lines.join('\n');
            // The panel draws the block and its padding: no margins of the
            // lines of the document.
            QTextCursor cursor(&part);
            for (QTextBlock b = part.begin(); b.isValid(); b = b.next()) {
                QTextBlockFormat format = b.blockFormat();
                format.setTopMargin(0);
                format.setBottomMargin(0);
                // The fence and its language, which the cut does not keep:
                // markCodeBlocks and the quote of the block read them.
                format.setProperty(QTextFormat::BlockCodeFence, QChar('`'));
                format.setProperty(QTextFormat::BlockCodeLanguage,
                                   segment.Language);
                cursor.setPosition(b.position());
                cursor.setBlockFormat(format);
            }
        } else if (part.toPlainText().trimmed().isEmpty()) {
            return;
        }
        markCodeBlocks(part);
        segment.Html = part.toHtml();
        segments.push_back(std::move(segment));
    };

    QTextBlock first;
    QTextBlock last;
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        const bool opens =
            !starts.empty() && starts[static_cast<size_t>(block.blockNumber())];
        const bool splits =
            first.isValid() &&
            (isFence(block) != isFence(first) ||
             (isFence(block) &&
              (starts.empty() ? languageOf(block) != languageOf(first)
                              : opens)));
        if (splits) {
            addSegment(first, last);
            first = QTextBlock();
        }
        if (!first.isValid()) {
            first = block;
        }
        last = block;
    }
    if (first.isValid()) {
        addSegment(first, last);
    }
    return segments;
}

}  // namespace roost::chat
