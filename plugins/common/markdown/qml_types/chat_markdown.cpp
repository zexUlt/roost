#include "common/markdown/qml_types/chat_markdown.hpp"

#include <QAbstractTextDocumentLayout>
#include <QFileInfo>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QQuickTextDocument>
#include <QRectF>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextLayout>
#include <QTextLength>
#include <QTextList>
#include <QTextTable>
#include <QUrl>

#include "common/markdown/qml_types/chat_quote.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace roost::chat {

namespace {

// The address of a local picture, or an empty one: only a relative address of
// a regular file, so that nothing is fetched. It is resolved from the folder of
// the document and may lie in any folder (`../images/x.png` of a report is
// legitimate, and no data leaves the machine); an absolute path and any scheme
// are cut.
QUrl localPicture(const QString& name, const QString& baseDir) {
    const QUrl url(name);
    if (baseDir.isEmpty() || !url.scheme().isEmpty() ||
        !url.authority().isEmpty() || url.path().startsWith('/')) {
        return {};
    }
    const QUrl file = QUrl::fromLocalFile(baseDir + '/').resolved(url);
    return QFileInfo(file.toLocalFile()).isFile() ? file : QUrl();
}

// The fonts of the headings, from the scale of the caller.
void styleHeadings(QTextDocument& document, const QVariantMap& options,
                   const QColor& color) {
    QTextCursor cursor(&document);
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        const int level = block.blockFormat().headingLevel();
        const QString key = level == 1 ? "headingFont" : "subheadingFont";
        if (level == 0 || !options.contains(key)) {
            continue;
        }
        const auto font = options.value(key).value<QFont>();
        // Not a heading for Qt: the HTML importer gives <h1> a relative size
        // that overrides the one set here. quoteOf does not read the level.
        QTextBlockFormat paragraph = block.blockFormat();
        paragraph.clearProperty(QTextFormat::HeadingLevel);
        const qreal line = QFontMetricsF(font).height();
        paragraph.setTopMargin(block.position() == 0 ? 0 : std::round(line));
        paragraph.setBottomMargin(std::round(line / 4));
        cursor.setPosition(block.position());
        cursor.setBlockFormat(paragraph);
        std::vector<std::pair<int, int>> spans;
        std::vector<QTextCharFormat> formats;
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            QTextCharFormat format = fragment.charFormat();
            // The size of the markdown reader is relative: it goes.
            format.clearProperty(QTextFormat::FontSizeAdjustment);
            if (font.pixelSize() > 0) {
                format.setProperty(QTextFormat::FontPixelSize,
                                   font.pixelSize());
            } else {
                format.setFontPointSize(font.pointSizeF());
            }
            format.setFontWeight(font.weight());
            if (color.isValid() && !format.isAnchor()) {
                format.setForeground(color);
            }
            spans.emplace_back(fragment.position(), fragment.length());
            formats.push_back(format);
        }
        for (size_t i = 0; i < spans.size(); ++i) {
            cursor.setPosition(spans[i].first);
            cursor.setPosition(spans[i].first + spans[i].second,
                               QTextCursor::KeepAnchor);
            cursor.setCharFormat(formats[i]);
        }
    }
}

// The reader of Qt drops a picture with no alt text at all: the viewer puts
// this one in, and takes it out again (also from code that reads `![](`).
const QChar NO_ALT(0xE000);

// What stands for a picture that is cut: its alt text, else the name of the
// file.
QString pictureText(const QTextImageFormat& image) {
    const QString alt =
        image.stringProperty(QTextFormat::ImageAltText).remove(NO_ALT);
    if (!alt.isEmpty()) {
        return alt;
    }
    const QUrl url(image.name());
    const QString name = url.scheme() == "data" ? QString() : url.fileName();
    return name.isEmpty() ? QStringLiteral("picture") : name;
}

}  // namespace

ChatMarkdown::ChatMarkdown(QObject* parent) : QObject(parent) {
    connect(&Highlighter_, &AsyncHighlighter::Done, this,
            &ChatMarkdown::revisionChanged);
}

QString ChatMarkdown::quote(QQuickTextDocument* document, int start,
                            int end) const {
    return quoteOf(document == nullptr ? nullptr : document->textDocument(),
                   start, end);
}

void ChatMarkdown::setIndentWidth(QQuickTextDocument* document,
                                  qreal width) const {
    if (document != nullptr) {
        document->textDocument()->setIndentWidth(width);
    }
}

QString ChatMarkdown::html(const QString& markdown, const QFont& font,
                           const QFont& codeFont, const QVariantMap& colors,
                           qreal padding, qreal labelHeight,
                           const QVariantMap& options) {
    QTextDocument document;
    document.setDefaultFont(font);
    QString source = markdown;
    if (!options.isEmpty()) {
        static const QRegularExpression EMPTY_ALT(R"(!\[\](?=[(\[]))");
        source.replace(EMPTY_ALT, QString("![") + NO_ALT + ']');
    }
    document.setMarkdown(source, QTextDocument::MarkdownFeatures(
                                     QTextDocument::MarkdownDialectGitHub) |
                                     QTextDocument::MarkdownNoHTML);
    if (!options.isEmpty()) {
        for (QTextCursor mark = document.find(QString(NO_ALT)); !mark.isNull();
             mark = document.find(QString(NO_ALT), mark)) {
            mark.removeSelectedText();
        }
    }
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
    HighlightCodeBlocks(document, markdown, Highlighter_, palette);
    styleHeadings(document, options, colors.value("heading").value<QColor>());
    const QString baseDir = options.value("baseDir").toString();
    for (auto it = images.rbegin(); it != images.rend(); ++it) {
        cursor.setPosition(it->first);
        cursor.setPosition(it->first + 1, QTextCursor::KeepAnchor);
        QTextImageFormat image = cursor.charFormat().toImageFormat();
        const QUrl file = localPicture(image.name(), baseDir);
        cursor.setPosition(it->first);
        cursor.setPosition(it->first + it->second, QTextCursor::KeepAnchor);
        if (file.isEmpty()) {
            if (options.isEmpty()) {
                cursor.removeSelectedText();
                continue;
            }
            // A new format: nothing of the picture is left in it.
            QTextCharFormat note;
            if (image.isAnchor()) {
                note.setAnchor(true);
                note.setAnchorHref(image.anchorHref());
            }
            note.setForeground(colors.value("muted").value<QColor>());
            cursor.insertText(pictureText(image), note);
            continue;
        }
        image.setName(file.toString(QUrl::FullyEncoded));
        int percent = 100;
        if (!options.isEmpty()) {
            // The percents are of the width of the document, not of the line:
            // a picture in a list takes 10% off per level, which holds while
            // the indent of a level is at most a tenth of the column. Pictures
            // in a table share the width, or they squeeze the text beside them
            // to a letter; past three columns the table is wider.
            if (const QTextTable* table = cursor.currentTable()) {
                percent = std::max(30, 100 / table->columns());
            } else if (const QTextList* list = cursor.block().textList()) {
                percent = std::max(50, 100 - 10 * list->format().indent());
            }
        }
        image.setMaximumWidth(
            QTextLength(QTextLength::PercentageLength, percent));
        cursor.setCharFormat(image);
    }
    // A table has no margin of its own and would lie on its neighbours.
    const qreal tableMargin = options.value("tableMargin").toReal();
    if (tableMargin > 0) {
        for (QTextFrame* frame : document.rootFrame()->childFrames()) {
            if (auto* table = qobject_cast<QTextTable*>(frame)) {
                QTextTableFormat format = table->format();
                format.setTopMargin(tableMargin);
                format.setBottomMargin(tableMargin);
                table->setFormat(format);
            }
        }
    }
    markCodeBlocks(document);
    reserveCodeChrome(document, padding, labelHeight);
    return document.toHtml();
}

QVariantList ChatMarkdown::codeBlocks(QQuickTextDocument* document,
                                      const QString& text, qreal itemWidth,
                                      qreal width, qreal height, qreal padding,
                                      qreal labelHeight) const {
    // Only what makes a binding run again: the layout is done when they change.
    Q_UNUSED(text)
    Q_UNUSED(itemWidth)
    Q_UNUSED(width)
    Q_UNUSED(height)
    QVariantList result;
    QTextDocument* doc =
        document == nullptr ? nullptr : document->textDocument();
    if (doc == nullptr) {
        return result;
    }
    QAbstractTextDocumentLayout* layout = doc->documentLayout();
    QVariantMap current;
    QStringList lines;
    QRectF rect;
    int state = 0;
    const auto flush = [&] {
        if (state > 0) {
            current["language"] = languageOfState(state);
            current["code"] = lines.join('\n');
            // The card: the lines with what reserveCodeChrome left around them.
            const qreal top =
                codeTopMargin(languageOfState(state), padding, labelHeight);
            current["x"] = rect.x() - padding;
            current["y"] = rect.y() - top;
            current["width"] = rect.width() + 2 * padding;
            current["height"] = rect.height() + top + padding;
            result.append(current);
        }
        state = 0;
        lines.clear();
    };
    for (QTextBlock block = doc->begin(); block.isValid();
         block = block.next()) {
        if (block.userState() != state) {
            flush();
        }
        if (block.userState() > 0) {
            QRectF box = layout->blockBoundingRect(block);
            // The bounding rect is as wide as the lines but starts at the left
            // edge of the document: the lines start where the margin and the
            // indent of a list end.
            if (const QTextLayout* lineLayout = block.layout();
                lineLayout != nullptr && lineLayout->lineCount() > 0) {
                box.setLeft(lineLayout->lineAt(0).x());
                box.setWidth(lineLayout->lineAt(0).width());
            }
            rect = state == 0 ? box : rect.united(box);
            state = block.userState();
            lines.append(block.text().replace(QChar::LineSeparator, '\n'));
        }
    }
    flush();
    return result;
}

}  // namespace roost::chat
