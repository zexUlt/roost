// The colours of the code blocks of the chat (plugins/chat/highlight): the real
// Prism in a real QJSEngine, and the real QTextDocument that the markdown
// becomes, with no QML engine.

#include <QRegularExpression>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>

#include "chat/highlight/code_highlighter.hpp"

using namespace roost::chat;

namespace {

const QColor COMMENT("#5a6a7a");
const QColor KEYWORD("#225fc2");
const QColor STRING("#2b7a3b");
const QColor NUMBER("#8b500b");
const QColor DELETED("#c0262d");
const QColor INSERTED("#2b7a3b");

CodePalette Palette() {
    CodePalette palette;
    palette[static_cast<size_t>(ETokenKind::Comment)] = COMMENT;
    palette[static_cast<size_t>(ETokenKind::Keyword)] = KEYWORD;
    palette[static_cast<size_t>(ETokenKind::String)] = STRING;
    palette[static_cast<size_t>(ETokenKind::Number)] = NUMBER;
    palette[static_cast<size_t>(ETokenKind::Deleted)] = DELETED;
    palette[static_cast<size_t>(ETokenKind::Inserted)] = INSERTED;
    return palette;
}

// The markdown that Load read last: what HighlightCodeBlocks is given with
// the document.
QString LAST_MARKDOWN;

// The document of a markdown, as ChatMarkdown::html makes it.
void Load(QTextDocument& document, const QString& markdown) {
    LAST_MARKDOWN = markdown;
    document.setMarkdown(markdown, QTextDocument::MarkdownFeatures(
                                       QTextDocument::MarkdownDialectGitHub) |
                                       QTextDocument::MarkdownNoHTML);
}

// The foreground of the fragment that starts with `text`; invalid when the
// text has none of its own or is not a fragment of its own.
QColor ColorOf(const QTextDocument& document, const QString& text) {
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (fragment.text() == text) {
                const QBrush brush = fragment.charFormat().foreground();
                return brush.style() == Qt::NoBrush ? QColor() : brush.color();
            }
        }
    }
    qWarning("no fragment of exactly %s", qPrintable(text));
    return {};
}

bool HasForeground(const QTextDocument& document) {
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            if (it.fragment().charFormat().foreground().style() !=
                Qt::NoBrush) {
                return true;
            }
        }
    }
    return false;
}

bool Has(const QList<CodeSpan>& spans, ETokenKind kind) {
    return std::any_of(
        spans.begin(), spans.end(),
        [kind](const CodeSpan& span) { return span.Kind == kind; });
}

}  // namespace

class ChatHighlightTest : public QObject {
    Q_OBJECT

private slots:
    void ACppKeywordAndCommentHaveColoursOfTheirOwn() {
        QTextDocument document;
        Load(document, "```cpp\nint x = 1;  // note\n```\n");
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
        QCOMPARE(ColorOf(document, "// note"), COMMENT);
        QCOMPARE(ColorOf(document, "1"), NUMBER);
        // The plain text of the line is none of them.
        QVERIFY(!ColorOf(document, " x = ").isValid());
        // What the window shows is the HTML, so the colours must be in it.
        const QString html = document.toHtml();
        QVERIFY(html.contains("color:#225fc2"));
        QVERIFY(html.contains("color:#5a6a7a"));
    }

    void ABlockWithNoLanguageIsLeftAlone() {
        QTextDocument document;
        Load(document, "```\nint x = 1; // note\n```\n\n    int y;\n");
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QVERIFY(!HasForeground(document));
        QCOMPARE(highlighter.JsCalls(), 0);
    }

    void ALanguageThatPrismDoesNotKnowIsLeftAlone() {
        CodeHighlighter highlighter;
        // The names that are properties of every object are not languages.
        for (const QString language :
             {"nosuchlang", "constructor", "__proto__", "extend", "toString",
              "insertBefore", "DFS"}) {
            QTextDocument document;
            Load(document, "```" + language + "\nint x = 1; // note\n```\n");
            HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter,
                                Palette());
            QVERIFY2(!HasForeground(document), qPrintable(language));
        }
    }

    // QJSEngine writes `\/` of a regular expression as `\\/` in `source`, and
    // Prism makes regular expressions of it again: without v4-source.js the
    // comment is taken for an operator.
    void ACommentWithASlashIsAComment() {
        CodeHighlighter highlighter;
        const QString cpp = "int a;  // see a/b";
        const auto spans = highlighter.Spans("cpp", cpp);
        QVERIFY(Has(spans, ETokenKind::Comment));
        for (const CodeSpan& span : spans) {
            if (span.Kind == ETokenKind::Comment) {
                QCOMPARE(span.Start, int(cpp.indexOf("//")));
                QCOMPARE(span.Length, int(cpp.size() - cpp.indexOf("//")));
            }
        }
        const QString js = "var r = /a\\/b/g;  // c / d";
        const auto jsSpans = highlighter.Spans("javascript", js);
        QVERIFY(Has(jsSpans, ETokenKind::Comment));
        QVERIFY(Has(jsSpans, ETokenKind::String));  // the regex
    }

    void EveryLanguageOfTheListIsColoured_data() {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QString>("code");
        QTest::newRow("c")
            << "c" << "#include <stdio.h>\nint main(void) { return 0; }\n";
        QTest::newRow("cpp")
            << "cpp" << "template <class T> struct S { T v; };  // x\n";
        QTest::newRow("c++") << "c++" << "// a\nauto x = 1;\n";
        QTest::newRow("javascript")
            << "javascript" << "const f = (a) => a + 1; // x\n";
        QTest::newRow("js") << "js" << "function f() { return 'a'; }\n";
        QTest::newRow("ts") << "ts" << "let a: number = 1; // c\n";
        QTest::newRow("py") << "py" << "def f(x):\n    return 'a'  # c\n";
        QTest::newRow("sh") << "sh" << "echo \"a\" # c\n";
        QTest::newRow("md") << "md" << "# Title\n\n- item `code`\n";
        QTest::newRow("golang") << "golang" << "package main // c\n";
        QTest::newRow("zsh") << "zsh" << "echo \"a\" # c\n";
        QTest::newRow("h") << "h" << "#include <stdio.h>\nint f(void);\n";
        QTest::newRow("hpp") << "hpp" << "// a\nauto x = 1;\n";
        QTest::newRow("rs") << "rs" << "fn main() { let x: u32 = 1; } // c\n";
        QTest::newRow("typescript")
            << "typescript"
            << "interface A { n: number }\nlet a: A = { n: 1 };\n";
        QTest::newRow("python")
            << "python" << "def f(x):\n    return 'a' + str(x)  # c\n";
        QTest::newRow("rust")
            << "rust" << "fn main() { let x: u32 = 1; } // c\n";
        QTest::newRow("go")
            << "go" << "package main\nfunc main() { x := 1 } // c\n";
        QTest::newRow("java")
            << "java" << "public class A { int x = 1; } // c\n";
        QTest::newRow("bash")
            << "bash" << "#!/bin/sh\nif [ -f x ]; then echo \"a\"; fi # c\n";
        QTest::newRow("json") << "json" << "{\"a\": [1, true, null, \"b\"]}\n";
        QTest::newRow("yaml") << "yaml" << "a: 1\nb:\n  - \"x\"  # c\n";
        QTest::newRow("markup")
            << "markup" << "<!-- c --><a href=\"x\">t</a>\n";
        QTest::newRow("html") << "html" << "<div class=\"a\">t</div>\n";
        QTest::newRow("css") << "css" << "a > b { color: #fff; } /* c */\n";
        QTest::newRow("sql")
            << "sql" << "SELECT a, 1 FROM t WHERE b = 'x'; -- c\n";
        QTest::newRow("markdown") << "markdown" << "# Title\n\n- item `code`\n";
        QTest::newRow("diff")
            << "diff" << "--- a\n+++ b\n@@ -1 +1 @@\n-old\n+new\n";
        QTest::newRow("qml")
            << "qml" << "Item { width: 10; onX: console.log('a') } // c\n";
    }

    void EveryLanguageOfTheListIsColoured() {
        QFETCH(QString, language);
        QFETCH(QString, code);
        CodeHighlighter highlighter;
        QVERIFY(!highlighter.Spans(language, code).isEmpty());
    }

    void ADiffFenceColoursItsAddedAndDeletedLines() {
        QTextDocument document;
        Load(document, "```diff\n-old\n+new\n```\n");
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "-old"), DELETED);
        QCOMPARE(ColorOf(document, "+new"), INSERTED);
    }

    void ACommentOverSeveralLinesIsColouredInEveryLine() {
        QTextDocument document;
        Load(document, "```c\n/* a\n b\n c */\nint x;\n```\n");
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "/* a"), COMMENT);
        QCOMPARE(ColorOf(document, " b"), COMMENT);
        QCOMPARE(ColorOf(document, " c */"), COMMENT);
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
    }

    // The spans are in UTF-16 units, as the positions of the document are.
    void ACharacterOutsideTheBasicPlaneDoesNotShiftTheColours() {
        QTextDocument document;
        Load(document,
             "```cpp\nconst char* s = \"\xF0\x9F\x99\x82\"; int x;\n```\n");
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "\"\xF0\x9F\x99\x82\""), STRING);
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
    }

    void AKindWithoutAColourStaysPlain() {
        QTextDocument document;
        Load(document, "```cpp\nint x; // c\n```\n");
        CodeHighlighter highlighter;
        CodePalette palette = Palette();
        palette[static_cast<size_t>(ETokenKind::Keyword)] = QColor();
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, palette);
        QVERIFY(!ColorOf(document, "int x; ").isValid());
        QCOMPARE(ColorOf(document, "// c"), COMMENT);
    }

    void TheSameBlockIsNotRunThroughPrismAgain() {
        CodeHighlighter highlighter;
        QTextDocument first;
        Load(first, "```cpp\nint x; // c\n```\n");
        HighlightCodeBlocks(first, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(highlighter.JsCalls(), 1);
        QTextDocument second;
        Load(second, "```cpp\nint x; // c\n```\n");
        HighlightCodeBlocks(second, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(highlighter.JsCalls(), 1);
        QCOMPARE(ColorOf(second, "int"), KEYWORD);
        // The language is part of the key, and so is the code.
        highlighter.Spans("c", "int x; // c");
        highlighter.Spans("cpp", "int y; // c");
        QCOMPARE(highlighter.JsCalls(), 3);
        // A language with no grammar is asked once too.
        highlighter.Spans("nosuchlang", "x");
        highlighter.Spans("nosuchlang", "x");
        QCOMPARE(highlighter.JsCalls(), 4);
    }

    void TheCacheIsBounded() {
        // Room for two codes of 400 characters and no more.
        CodeHighlighter highlighter(1000);
        const QString a = "// a" + QString(400, 'a');
        const QString b = "// b" + QString(400, 'a');
        const QString c = "// c" + QString(400, 'a');
        highlighter.Spans("c", a);
        highlighter.Spans("c", b);
        highlighter.Spans("c", c);
        QCOMPARE(highlighter.JsCalls(), 3);
        highlighter.Spans("c", c);
        QCOMPARE(highlighter.JsCalls(), 3);
        highlighter.Spans("c", a);  // gone: the room went to the later ones
        QCOMPARE(highlighter.JsCalls(), 4);
    }

    void ACodeThatIsTooLongIsNotColoured() {
        CodeHighlighter highlighter;
        const QString fits =
            "// " + QString(CodeHighlighter::MAX_CODE_CHARACTERS - 3, 'a');
        QVERIFY(!highlighter.Spans("c", fits).isEmpty());
        QVERIFY(highlighter.Spans("c", fits + "a").isEmpty());
        QCOMPARE(highlighter.JsCalls(), 1);
    }

    // 8000 newlines in a markdown fence take 1.5 s in Prism (quadratic): the
    // watchdog interrupts it and the code stays plain. What is checked is the
    // count of interrupts, not a time. Without the watchdog it is 0.
    void APathologicalCodeIsInterruptedAndStaysPlain() {
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("Prism took more than"));
        CodeHighlighter highlighter;
        const QString code(8000, QChar('\n'));
        QVERIFY(highlighter.Spans("md", code).isEmpty());
        QCOMPARE(highlighter.Interrupts(), 1);
        // The interrupt is over: the next code is run and coloured.
        QVERIFY(!highlighter.Spans("c", "int x; // c").isEmpty());
        QCOMPARE(highlighter.Interrupts(), 1);
        // The same code is kept with no colour, not run to the limit again.
        QVERIFY(highlighter.Spans("md", code).isEmpty());
        QCOMPARE(highlighter.JsCalls(), 2);
        QCOMPARE(highlighter.Interrupts(), 1);
    }

    // The document does not tell where a fence ends and the next of the same
    // language begins (every property of the blocks is the same), so the
    // fences of the markdown do: the open comment of the first is not that of
    // the second (it would be one comment).
    void NeighbouringFencesOfOneLanguageAreNotOneCode_data() {
        QTest::addColumn<QString>("markdown");
        QTest::newRow("fences") << "```c\n/* a\n```\n```c\nint x;\n```\n";
        QTest::newRow("list items")
            << "- ```c\n  /* a\n  ```\n- ```c\n  int x;\n  ```\n";
        QTest::newRow("tildes after blank lines")
            << "~~~c\n/* a\n\n~~~\n\n~~~c\nint x;\n~~~\n";
    }

    void NeighbouringFencesOfOneLanguageAreNotOneCode() {
        QFETCH(QString, markdown);
        QTextDocument document;
        Load(document, markdown);
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
        QCOMPARE(ColorOf(document, "/* a"), COMMENT);
        QCOMPARE(highlighter.JsCalls(), 2);
    }

    void NothingIsRunBeforeThereIsACodeToColour() {
        CodeHighlighter highlighter;
        QVERIFY(highlighter.Spans("", "int x;").isEmpty());
        QVERIFY(highlighter.Spans("c", "").isEmpty());
        QCOMPARE(highlighter.JsCalls(), 0);
    }

    // What an agent writes, or a stream that has just begun a fence: no
    // colour, and no failure.
    void AnOddFenceDoesNotFail_data() {
        QTest::addColumn<QString>("markdown");
        QTest::newRow("open") << "```cpp\nint x;";
        QTest::newRow("empty") << "```cpp\n```\n";
        QTest::newRow("info with words") << "```cpp title=a.cpp\nint x;\n```\n";
        QTest::newRow("upper case") << "```CPP\nint x;\n```\n";
        QTest::newRow("tilde") << "~~~rust\nfn f() {}\n~~~\n";
        QTest::newRow("adjacent")
            << "```c\nint a;\n```\n```python\ndef f(): pass\n```\n";
    }

    void AnOddFenceDoesNotFail() {
        QFETCH(QString, markdown);
        QTextDocument document;
        Load(document, markdown);
        CodeHighlighter highlighter;
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QVERIFY(!document.toHtml().isEmpty());
    }
};

QTEST_MAIN(ChatHighlightTest)
#include "chat_highlight_test.moc"
