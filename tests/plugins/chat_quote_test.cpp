// The quote of a range of a message
// (plugins/common/markdown/qml_types/chat_quote): the real QTextDocument that
// the markdown becomes and then the HTML that the feed hands to a TextEdit, the
// real fragment writer of Qt, no QML engine.

#include <QFont>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>

#include <memory>

#include "common/markdown/qml_types/chat_quote.hpp"

using namespace roost::chat;

namespace {

// The document as the TextEdit of the feed has it: markdown, to HTML, to a
// document of its own. The font is the feed's (rowFont is Medium), as in
// ChatMarkdown::html: every fragment carries font-weight 500.
std::unique_ptr<QTextDocument> Message(const QString& markdown) {
    QTextDocument parsed;
    QFont font;
    font.setWeight(QFont::Medium);
    parsed.setDefaultFont(font);
    parsed.setMarkdown(markdown, QTextDocument::MarkdownDialectGitHub);
    markCodeBlocks(parsed);
    auto document = std::make_unique<QTextDocument>();
    document->setHtml(parsed.toHtml());
    return document;
}

// The position of the first `text` in the document (a block break counts one,
// as in the plain text).
int Where(const QTextDocument& document, const QString& text) {
    return static_cast<int>(document.toPlainText().indexOf(text));
}

// The quote of the first `phrase` of the document.
QString Quote(QTextDocument& document, const QString& phrase) {
    const QTextCursor found = document.find(phrase);
    return found.isNull() ? QStringLiteral("not found")
                          : quoteOf(&document, found.selectionStart(),
                                    found.selectionEnd());
}

}  // namespace

class ChatQuoteTest : public QObject {
    Q_OBJECT

private slots:
    void APartOfALineIsAQuoteLine() {
        auto document = Message("The build failed on the second step.");
        QCOMPARE(Quote(*document, "failed on the second"),
                 QStringLiteral("> failed on the second"));
    }

    void SeveralParagraphsAreQuotedWithAnEmptyQuoteLineBetween() {
        auto document = Message("First paragraph.\n\nSecond paragraph.");
        QCOMPARE(quoteOf(document.get(), 0, document->characterCount()),
                 QStringLiteral("> First paragraph.\n>\n> Second paragraph."));
    }

    void APartOfTwoParagraphsKeepsBothParts() {
        auto document = Message("First paragraph.\n\nSecond paragraph.");
        const int start = Where(*document, "paragraph.");
        const int end = Where(*document, "Second") + 6;
        QCOMPARE(quoteOf(document.get(), start, end),
                 QStringLiteral("> paragraph.\n>\n> Second"));
    }

    void ACodeBlockStaysFencedInsideTheQuote() {
        auto document = Message("Run:\n\n```sh\nmake check\nmake test\n```\n");
        const int start = Where(*document, "make check");
        const QString quote =
            quoteOf(document.get(), start, document->characterCount());
        QVERIFY2(quote.startsWith("> ```"), qPrintable(quote));
        QVERIFY2(quote.contains("> make check\n> make test\n> ```"),
                 qPrintable(quote));
    }

    void AWholeMessageWithCodeKeepsTheTextAroundIt() {
        auto document = Message("Run:\n\n```\nmake check\n```\n\nThen wait.");
        const QString quote =
            quoteOf(document.get(), 0, document->characterCount());
        QCOMPARE(quote,
                 QStringLiteral("> Run:\n>\n> ```\n> make check\n> ```\n>\n> "
                                "Then wait."));
    }

    void TheFontOfTheFeedIsNotBold() {
        auto document = Message("Plain words here.");
        QCOMPARE(quoteOf(document.get(), 0, document->characterCount()),
                 QStringLiteral("> Plain words here."));
    }

    void ARealBoldAndAHeadingSurviveTheQuote() {
        auto document = Message("# Title\n\nSome **strong** words.");
        QCOMPARE(quoteOf(document.get(), 0, document->characterCount()),
                 QStringLiteral("> # Title\n>\n> Some **strong** words."));
    }

    void TheLanguageOfAFenceIsKept() {
        auto document = Message("Run:\n\n```sh\nmake check\n```\n");
        QCOMPARE(quoteOf(document.get(), 0, document->characterCount()),
                 QStringLiteral("> Run:\n>\n> ```sh\n> make check\n> ```"));
    }

    void TwoFencesInARowStayTwoWhenTheirLanguagesDiffer() {
        auto document = Message("```sh\nmake\n```\n\n```py\nx = 1\n```\n");
        QCOMPARE(quoteOf(document.get(), 0, document->characterCount()),
                 QStringLiteral(
                     "> ```sh\n> make\n> ```\n>\n> ```py\n> x = 1\n> ```"));
    }

    void AnEmptyRangeIsAnEmptyQuote() {
        auto document = Message("Some text.");
        QVERIFY(quoteOf(document.get(), 3, 3).isEmpty());
        QVERIFY(quoteOf(nullptr, 0, 3).isEmpty());
    }

    void AReversedRangeIsTheSameRange() {
        auto document = Message("Some text.");
        QCOMPARE(quoteOf(document.get(), 5, 0), quoteOf(document.get(), 0, 5));
    }

    void ALongSelectionIsQuotedWhole() {
        QString markdown;
        for (int i = 0; i < 400; ++i) {
            markdown += QString("Line number %1 of a long answer.\n\n").arg(i);
        }
        auto document = Message(markdown);
        const QString quote =
            quoteOf(document.get(), 0, document->characterCount());
        QVERIFY(quote.contains("> Line number 0 of a long answer."));
        QVERIFY(quote.endsWith("> Line number 399 of a long answer."));
        QCOMPARE(quote.count("Line number"), 400);
    }
};

QTEST_MAIN(ChatQuoteTest)
#include "chat_quote_test.moc"
