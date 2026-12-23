// The colours of the code blocks of the chat
// (plugins/common/markdown/highlight): the real Prism in a real QJSEngine, and
// the real QTextDocument that the markdown becomes, with no QML engine.

#include <QRegularExpression>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>

#include "common/markdown/highlight/code_highlighter.hpp"

using namespace roost::chat;

namespace {

// The most that a wait for the thread of the engine takes when it hangs, not
// an estimate of how long it takes: the 16 KiB of newlines of a markdown fence
// hold the thread for 1.4 s, several times that under a sanitizer.
constexpr int TIMEOUT_MS = 60000;

// The limit of the watchdog in the tests of it: far under the time of the
// pathological codes (a second and more), far over a code of a line. The
// other tests keep the limit of the product, which a slow machine does not
// reach with an ordinary block.
constexpr int SHORT_WATCHDOG_MS = 50;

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

// Colours the document as the window does: the first pass finds nothing in
// the cache and sends the codes to the thread, the second, once it has
// answered, finds the colours.
// False when the thread did not answer: the caller fails the case.
bool Highlight(QTextDocument& document, AsyncHighlighter& highlighter,
               const CodePalette& palette) {
    HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, palette);
    if (!QTest::qWaitFor([&] { return highlighter.Idle(); }, TIMEOUT_MS)) {
        return false;
    }
    HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, palette);
    return true;
}

// The spans of a code from the thread, once it has answered.
QList<CodeSpan> SpansOf(AsyncHighlighter& highlighter, const QString& language,
                        const QString& code) {
    highlighter.Spans(language, code);
    if (!QTest::qWaitFor([&] { return highlighter.Idle(); }, TIMEOUT_MS)) {
        return {};
    }
    return highlighter.Spans(language, code);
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

// What the delegates of the feed do: every text that is shown asks again for
// its codes on Done. `Shown` is those codes.
using Shown = QList<std::pair<QString, QString>>;

}  // namespace

class ChatHighlightTest : public QObject {
    Q_OBJECT

private slots:
    void ACppKeywordAndCommentHaveColoursOfTheirOwn() {
        QTextDocument document;
        Load(document, "```cpp\nint x = 1;  // note\n```\n");
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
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
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
        QVERIFY(!HasForeground(document));
        QCOMPARE(highlighter.JsCalls(), 0);
    }

    void ALanguageThatPrismDoesNotKnowIsLeftAlone() {
        AsyncHighlighter highlighter;
        // The names that are properties of every object are not languages.
        for (const QString language :
             {"nosuchlang", "constructor", "__proto__", "extend", "toString",
              "insertBefore", "DFS"}) {
            QTextDocument document;
            Load(document, "```" + language + "\nint x = 1; // note\n```\n");
            QVERIFY(Highlight(document, highlighter, Palette()));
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
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
        QCOMPARE(ColorOf(document, "-old"), DELETED);
        QCOMPARE(ColorOf(document, "+new"), INSERTED);
    }

    void ACommentOverSeveralLinesIsColouredInEveryLine() {
        QTextDocument document;
        Load(document, "```c\n/* a\n b\n c */\nint x;\n```\n");
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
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
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
        QCOMPARE(ColorOf(document, "\"\xF0\x9F\x99\x82\""), STRING);
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
    }

    void AKindWithoutAColourStaysPlain() {
        QTextDocument document;
        Load(document, "```cpp\nint x; // c\n```\n");
        AsyncHighlighter highlighter;
        CodePalette palette = Palette();
        palette[static_cast<size_t>(ETokenKind::Keyword)] = QColor();
        QVERIFY(Highlight(document, highlighter, palette));
        QVERIFY(!ColorOf(document, "int x; ").isValid());
        QCOMPARE(ColorOf(document, "// c"), COMMENT);
    }

    void TheSameBlockIsNotRunThroughPrismAgain() {
        AsyncHighlighter highlighter;
        QTextDocument first;
        Load(first, "```cpp\nint x; // c\n```\n");
        QVERIFY(Highlight(first, highlighter, Palette()));
        QCOMPARE(highlighter.JsCalls(), 1);
        QTextDocument second;
        Load(second, "```cpp\nint x; // c\n```\n");
        HighlightCodeBlocks(second, LAST_MARKDOWN, highlighter, Palette());
        // Coloured at once, from the cache.
        QCOMPARE(ColorOf(second, "int"), KEYWORD);
        QVERIFY(highlighter.Idle());
        QCOMPARE(highlighter.JsCalls(), 1);
        // The language is part of the key, and so is the code.
        SpansOf(highlighter, "c", "int x; // c");
        SpansOf(highlighter, "cpp", "int y; // c");
        QCOMPARE(highlighter.JsCalls(), 3);
        // A language with no grammar is asked once too.
        SpansOf(highlighter, "nosuchlang", "x");
        SpansOf(highlighter, "nosuchlang", "x");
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

    // 8000 newlines in a markdown fence take 1.6 s in Prism (quadratic): the
    // watchdog interrupts it and the code stays plain. What is
    // checked is the count of interrupts, not a time. Without the watchdog it
    // is 0.
    void APathologicalCodeIsInterruptedAndStaysPlain() {
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("Prism took more than"));
        CodeHighlighter highlighter(CodeHighlighter::CACHE_COST,
                                    SHORT_WATCHDOG_MS);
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

    // The thread of the engine is held at the barrier of the test, so that
    // nothing here depends on how long Prism takes: the call that asks for the
    // colours of a code that takes a second comes back at once with none, and
    // the GUI thread goes on while the thread is held.
    void APathologicalCodeDoesNotHoldTheGuiThread() {
        QSemaphore started;
        QSemaphore go;
        AsyncHighlighter highlighter(
            CodeHighlighter::CACHE_COST,
            [&] {
                started.release();
                go.tryAcquire(1, TIMEOUT_MS);
            },
            SHORT_WATCHDOG_MS);
        const QString code(CodeHighlighter::MAX_CODE_CHARACTERS, QChar('\n'));
        QVERIFY(highlighter.Spans("md", code).isEmpty());
        QVERIFY(started.tryAcquire(1, TIMEOUT_MS));
        // The job is held in the thread: not done, and not run a second time
        // by a second ask (the stream asks at every delta).
        QVERIFY(!highlighter.Idle());
        QVERIFY(highlighter.Spans("md", code).isEmpty());
        QCOMPARE(highlighter.JsCalls(), 0);
        QCOMPARE(highlighter.Revision(), 0);
        QTextDocument document;
        Load(document, "```md\n" + code + "\n```\n```c\nint x;\n```\n");
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QVERIFY(!HasForeground(document));
        // The run goes to its end (interrupted by the watchdog),
        // and the next code is run and coloured.
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("Prism took more than"));
        go.release(1000);
        QVERIFY(
            QTest::qWaitFor([&] { return highlighter.Idle(); }, TIMEOUT_MS));
        QVERIFY(!SpansOf(highlighter, "c", "int x;").isEmpty());
    }

    void ABlockIsColouredAndTheRevisionGrowsWhenTheJobIsDone() {
        AsyncHighlighter highlighter;
        QSignalSpy done(&highlighter, &AsyncHighlighter::Done);
        QTextDocument document;
        Load(document, "```cpp\nint x;  // note\n```\n");
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QVERIFY(!HasForeground(document));
        QCOMPARE(highlighter.Revision(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(highlighter.Revision(), 1, TIMEOUT_MS);
        QCOMPARE(done.count(), 1);
        HighlightCodeBlocks(document, LAST_MARKDOWN, highlighter, Palette());
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
        QCOMPARE(ColorOf(document, "// note"), COMMENT);
    }

    // The thread is held in the first job while a stream makes three longer
    // codes of its block: the two in the middle are never run, and a code of
    // another language waiting beside them is.
    void TheJobsOfAStreamThatAreOutOfDateAreNotRun() {
        QSemaphore started;
        QSemaphore go;
        AsyncHighlighter highlighter(CodeHighlighter::CACHE_COST, [&] {
            started.release();
            go.tryAcquire(1, TIMEOUT_MS);
        });
        highlighter.Spans("cpp", "int a;");
        QVERIFY(started.tryAcquire(1, TIMEOUT_MS));
        highlighter.Spans("cpp", "int a; // x");
        highlighter.Spans("c", "int b;");
        highlighter.Spans("cpp", "int a; // xy");
        highlighter.Spans("cpp", "int a; // xyz");
        go.release(1000);
        QVERIFY(
            QTest::qWaitFor([&] { return highlighter.Idle(); }, TIMEOUT_MS));
        QCOMPARE(highlighter.JsCalls(), 3);
        QVERIFY(Has(highlighter.Spans("cpp", "int a; // xyz"),
                    ETokenKind::Comment));
        QVERIFY(Has(highlighter.Spans("c", "int b;"), ETokenKind::Keyword));
        QCOMPARE(highlighter.JsCalls(), 3);
    }

    // The first of the codes starts at once and the rest of them are queued
    // behind it, before the thread has answered (the GUI thread is here), so
    // that of 19 codes in all two do not fit the queue of 16: the python and
    // the first of the texts. None of the others has spans, so no job of them
    // makes a Done, and the python is asked for again only by the Done that
    // comes when the queue is empty.
    void ACodeThatWasDroppedForRoomIsRunAfterTheOthers() {
        AsyncHighlighter highlighter;
        Shown shown = {{"bash", "ls -la"}, {"python", "x = 1  # c"}};
        for (int i = 0; i < 17; ++i) {
            shown.append({"text", QString("t%1").arg(i)});
        }
        connect(&highlighter, &AsyncHighlighter::Done, &highlighter, [&] {
            for (const auto& [language, code] : shown) {
                highlighter.Spans(language, code);
            }
        });
        for (const auto& [language, code] : shown) {
            highlighter.Spans(language, code);
        }
        QTRY_VERIFY_WITH_TIMEOUT(highlighter.Idle(), TIMEOUT_MS);
        // Nobody asked since the thread went idle: the colours are there.
        QVERIFY(!highlighter.Spans("python", "x = 1  # c").isEmpty());
        QCOMPARE(highlighter.JsCalls(), 19);
    }

    // The Done is one for the queue, not one for a job: the handler of it lays
    // out every text that is shown again.
    void ManyCodesGiveFewDonesNotOneForEachCode() {
        AsyncHighlighter highlighter;
        Shown shown;
        for (int i = 0; i < 40; ++i) {
            shown.append({"cpp", QString("int a%1; // c").arg(i)});
        }
        int passes = 0;
        connect(&highlighter, &AsyncHighlighter::Done, &highlighter, [&] {
            ++passes;
            for (const auto& [language, code] : shown) {
                highlighter.Spans(language, code);
            }
        });
        for (const auto& [language, code] : shown) {
            highlighter.Spans(language, code);
        }
        QTRY_VERIFY_WITH_TIMEOUT(passes > 0 && highlighter.Idle(), TIMEOUT_MS);
        QCOMPARE(highlighter.JsCalls(), 40);
        for (const auto& [language, code] : shown) {
            QVERIFY(!highlighter.Spans(language, code).isEmpty());
        }
        // 40 codes in rounds of 17 are three Dones; one for each is 40.
        QVERIFY2(passes <= 4, qPrintable(QString::number(passes)));
        QCOMPARE(highlighter.Revision(), passes);
    }

    // The cache has room for one of the two codes that are shown: each run
    // takes the room of the other and used to ask for it again, for good.
    // The handler stops asking after 50 Dones, so that the case does not hang.
    void ACacheThatIsTooSmallForTheShownCodesDoesNotRunThemInACircle() {
        AsyncHighlighter highlighter(80);
        const Shown shown = {{"c", "// a" + QString(40, 'a')},
                             {"c", "// b" + QString(40, 'b')}};
        int passes = 0;
        connect(&highlighter, &AsyncHighlighter::Done, &highlighter, [&] {
            if (++passes > 50) {
                return;
            }
            for (const auto& [language, code] : shown) {
                highlighter.Spans(language, code);
            }
        });
        for (const auto& [language, code] : shown) {
            highlighter.Spans(language, code);
        }
        QTRY_VERIFY_WITH_TIMEOUT(passes > 0 && highlighter.Idle(), TIMEOUT_MS);
        QVERIFY2(highlighter.JsCalls() <= 4,
                 qPrintable(QString::number(highlighter.JsCalls())));
        QVERIFY(passes <= 4);
    }

    // A stream puts every prefix of its block in the cache; the longer code
    // takes the room of the shorter, and the finished block beside it stays.
    void AStreamDoesNotPushOutTheBlocksThatAreDone() {
        AsyncHighlighter highlighter(200);
        const QString done = "// x" + QString(40, 'x');
        QVERIFY(!SpansOf(highlighter, "c", done).isEmpty());
        for (int k = 1; k <= 6; ++k) {
            QVERIFY(!SpansOf(highlighter, "c", "// y" + QString(10 * k, 'y'))
                         .isEmpty());
        }
        QCOMPARE(highlighter.JsCalls(), 7);
        QVERIFY(!highlighter.Spans("c", done).isEmpty());
        QCOMPARE(highlighter.JsCalls(), 7);
    }

    // Four spaces make a code with an indent, not a fence: it is not one of the
    // fences of the text, or the fences of the document do not add up with them
    // and the two that follow are one code.
    void AnIndentedRowOfBackticksIsNotAFence() {
        QTextDocument document;
        Load(document,
             "    ```c\n    int a;\n    ```\n\n```c\n/* a\n```\n```c\nint "
             "x;\n```\n");
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
        QCOMPARE(ColorOf(document, "int"), KEYWORD);
        QCOMPARE(ColorOf(document, "/* a"), COMMENT);
    }

    void TheQueueIsBounded() {
        QSemaphore started;
        QSemaphore go;
        AsyncHighlighter highlighter(CodeHighlighter::CACHE_COST, [&] {
            started.release();
            go.tryAcquire(1, TIMEOUT_MS);
        });
        highlighter.Spans("c", "int held;");
        QVERIFY(started.tryAcquire(1, TIMEOUT_MS));
        // None of these is the start of another: all of them wait.
        const int asked = static_cast<int>(AsyncHighlighter::MAX_QUEUE) + 5;
        for (int i = 0; i < asked; ++i) {
            highlighter.Spans("c", QString("int a%1;").arg(i));
        }
        go.release(1000);
        QVERIFY(
            QTest::qWaitFor([&] { return highlighter.Idle(); }, TIMEOUT_MS));
        // The held one and the last MAX_QUEUE.
        QCOMPARE(highlighter.JsCalls(),
                 1 + static_cast<int>(AsyncHighlighter::MAX_QUEUE));
    }

    // The thread is stopped by the destructor in the middle of a run of
    // Prism: the code is a second long in one RegExp.exec, nothing is waited
    // for but that, and a QThread that is still running when it is destroyed
    // would abort the test.
    void TheThreadStopsWhenTheHighlighterIsDestroyedInTheMiddleOfARun() {
        QSemaphore started;
        auto highlighter = std::make_unique<AsyncHighlighter>(
            CodeHighlighter::CACHE_COST, [&] { started.release(); });
        highlighter->Spans(
            "md", QString(CodeHighlighter::MAX_CODE_CHARACTERS, QChar('\n')));
        QVERIFY(started.tryAcquire(1, TIMEOUT_MS));
        QVERIFY(!highlighter->Idle());
        highlighter.reset();
    }

    void AHighlighterThatRanNothingIsDestroyedAtOnce() {
        AsyncHighlighter highlighter;
        QVERIFY(highlighter.Idle());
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
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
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
        AsyncHighlighter highlighter;
        QVERIFY(Highlight(document, highlighter, Palette()));
        QVERIFY(!document.toHtml().isEmpty());
    }
};

QTEST_MAIN(ChatHighlightTest)
#include "chat_highlight_test.moc"
