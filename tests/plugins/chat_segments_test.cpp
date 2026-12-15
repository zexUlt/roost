// The segments of a message of the chat (plugins/chat/qml_types/
// chat_segments): the real QTextDocument that the markdown becomes, cut into
// prose and fenced blocks, with no QML engine.

#include <QFont>
#include <QTest>

#include "chat/qml_types/chat_segments.hpp"

using namespace roost::chat;

namespace {

std::vector<MarkdownSegment> Segments(const QString& markdown) {
    AsyncHighlighter highlighter;
    return segmentsOf(markdown, QFont(), QFont(), {}, highlighter);
}

}  // namespace

class ChatSegmentsTest : public QObject {
    Q_OBJECT

private slots:
    void ProseACppBlockAndMoreProseAreThreeSegments() {
        const auto segments = Segments(
            "Guard it:\n\n```cpp\n#if A\nint x;\n```\n\nThen **rebuild**.");
        QCOMPARE(segments.size(), size_t(3));
        QVERIFY(!segments[0].IsCode);
        QVERIFY(segments[0].Html.contains("Guard it:"));
        QVERIFY(segments[1].IsCode);
        QCOMPARE(segments[1].Language, QStringLiteral("cpp"));
        QCOMPARE(segments[1].Code, QStringLiteral("#if A\nint x;"));
        QVERIFY(!segments[1].Html.contains("Guard"));
        QVERIFY(segments[1].Html.contains("int x;"));
        QVERIFY(!segments[2].IsCode);
        QVERIFY(segments[2].Html.contains("rebuild"));
        QVERIFY(!segments[2].Html.contains("int x;"));
    }

    void ABlockWithoutALanguageHasAnEmptyLanguage() {
        const auto segments = Segments("```\nplain  text\n  indented\n```");
        QCOMPARE(segments.size(), size_t(1));
        QVERIFY(segments[0].IsCode);
        QCOMPARE(segments[0].Language, QString());
        QCOMPARE(segments[0].Code, QStringLiteral("plain  text\n  indented"));
    }

    void AnUnclosedBlockWhileStreamingIsCodeToTheEnd() {
        const auto segments = Segments("Look:\n\n```sh\nmake -j4\nctest");
        QCOMPARE(segments.size(), size_t(2));
        QVERIFY(!segments[0].IsCode);
        QVERIFY(segments[1].IsCode);
        QCOMPARE(segments[1].Language, QStringLiteral("sh"));
        QCOMPARE(segments[1].Code, QStringLiteral("make -j4\nctest"));
    }

    void TwoBlocksInOneMessageAreTwoSegments() {
        const auto segments =
            Segments("```cpp\nint a;\n```\n\nand\n\n```py\nb = 1\n```");
        QCOMPARE(segments.size(), size_t(3));
        QCOMPARE(segments[0].Code, QStringLiteral("int a;"));
        QCOMPARE(segments[0].Language, QStringLiteral("cpp"));
        QVERIFY(!segments[1].IsCode);
        QCOMPARE(segments[2].Code, QStringLiteral("b = 1"));
        QCOMPARE(segments[2].Language, QStringLiteral("py"));
    }

    void TwoBlocksOfOneLanguageWithNothingBetweenStayTwo() {
        const auto segments =
            Segments("```cpp\nint a;\n```\n```cpp\nint b;\n```");
        QCOMPARE(segments.size(), size_t(2));
        QCOMPARE(segments[0].Code, QStringLiteral("int a;"));
        QCOMPARE(segments[1].Code, QStringLiteral("int b;"));
    }

    void TheCodeIsTheTextNotTheHtml() {
        const auto segments = Segments("```html\n<b>x</b> & y\n```");
        QCOMPARE(segments.size(), size_t(1));
        QCOMPARE(segments[0].Code, QStringLiteral("<b>x</b> & y"));
    }

    void ALinkOfProseKeepsItsAnchor() {
        const auto segments =
            Segments("See [the docs](https://example.com/a).");
        QCOMPARE(segments.size(), size_t(1));
        QVERIFY(segments[0].Html.contains("href=\"https://example.com/a\""));
    }
};

QTEST_MAIN(ChatSegmentsTest)
#include "chat_segments_test.moc"
