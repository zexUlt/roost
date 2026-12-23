#include "common/markdown/qml_types/chat_quote.hpp"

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

// The languages of the fences that were marked: the state of a block is 1 + the
// index here ("" first). shortcut: a language past the 64th is marked as none,
// to keep the table small whatever an agent writes.
QStringList& knownLanguages() {
    static QStringList languages{QString()};
    return languages;
}

int stateOf(const QString& language) {
    QStringList& languages = knownLanguages();
    qsizetype index = languages.indexOf(language);
    if (index < 0 && languages.size() < 64) {
        languages.append(language);
        index = languages.size() - 1;
    }
    return 1 + static_cast<int>(std::max<qsizetype>(index, 0));
}

// The fence is longer than any run of backticks in the code.
QString fenced(const QStringList& lines, const QString& language) {
    const QString code = lines.join('\n');
    QString fence = QStringLiteral("```");
    while (code.contains(fence)) {
        fence += '`';
    }
    return fence + language + '\n' + code + '\n' + fence;
}

}  // namespace

void markCodeBlocks(QTextDocument& document) {
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        if (block.blockFormat().hasProperty(QTextFormat::BlockCodeFence)) {
            block.setUserState(stateOf(block.blockFormat().stringProperty(
                QTextFormat::BlockCodeLanguage)));
        }
    }
}

qreal codeTopMargin(const QString& language, qreal padding, qreal header) {
    // Without a language there is no line of its own, but Copy still stands in
    // the corner and the first line must not run under it.
    return language.isEmpty() ? header + codeGap(padding)
                              : padding + header + codeGap(padding);
}

QString languageOfState(int state) { return knownLanguages().value(state - 1); }

void reserveCodeChrome(QTextDocument& document, qreal padding, qreal header) {
    QTextCursor cursor(&document);
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        const int state = block.userState();
        if (state <= 0) {
            continue;
        }
        QTextBlockFormat format;
        format.setLeftMargin(block.blockFormat().leftMargin() + padding);
        format.setRightMargin(block.blockFormat().rightMargin() + padding);
        format.setTopMargin(
            block.previous().isValid() && block.previous().userState() == state
                ? 0
                : codeTopMargin(languageOfState(state), padding, header) +
                      2 * codeGap(padding));
        format.setBottomMargin(block.next().isValid() &&
                                       block.next().userState() == state
                                   ? 0
                                   : padding + 2 * codeGap(padding));
        cursor.setPosition(block.position());
        cursor.mergeBlockFormat(format);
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
    int state = 0;
    int from = -1;
    int to = -1;
    QStringList codeLines;
    const auto flush = [&] {
        if (from < 0) {
            return;
        }
        if (state > 0) {
            parts.append(fenced(codeLines, knownLanguages().value(state - 1)));
        } else {
            QTextCursor cursor(document);
            cursor.setPosition(from);
            cursor.setPosition(to, QTextCursor::KeepAnchor);
            // A copy, not the live document: normalizing weight below must
            // not change how the message still on screen looks.
            QTextDocument scratch;
            QTextCursor paste(&scratch);
            paste.insertFragment(QTextDocumentFragment(cursor));
            // The feed font (rowFont) is Medium, so html() writes
            // font-weight 500 into every fragment, and toMarkdown writes "**"
            // for any weight above Normal. A weight below Bold is that font,
            // not emphasis: Normal drops the false bold, a real one stays.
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
        const int blockState = std::max(0, block.userState());
        if (from >= 0 && blockState != state) {
            flush();
        }
        if (from < 0) {
            state = blockState;
            from = blockFrom;
        }
        to = blockTo;
        if (state > 0) {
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
