// ChatMarkdown::html of module RoostChat, pinned for one sample: the built
// plugin loaded from its own directory, the singleton the panel calls.

#include <QColor>
#include <QFile>
#include <QFont>
#include <QFontInfo>
#include <QQmlEngine>
#include <QSignalSpy>
#include <QTest>
#include <QVariantMap>

namespace {

constexpr int TIMEOUT_MS = 10000;

const QString SAMPLE = QStringLiteral(
    "# Title\n"
    "\n"
    "See [the docs](https://example.invalid/docs) and `inline`.\n"
    "\n"
    "- one\n"
    "- two\n"
    "\n"
    "| name | size |\n"
    "|------|------|\n"
    "| a    | 1    |\n"
    "\n"
    "![picture](https://example.invalid/p.png)\n"
    "\n"
    "```js\n"
    "const answer = 42; // why\n"
    "```\n");

}  // namespace

class ChatMarkdownTest : public QObject {
    Q_OBJECT

private slots:
    void TheHtmlOfASampleIsPinned() {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(CHAT_QML_IMPORT_PATH));
        QObject* markdown =
            engine.singletonInstance<QObject*>("RoostChat", "ChatMarkdown");
        QVERIFY(markdown != nullptr);

        // A family no system has: it is written as given.
        QFont font(QStringLiteral("Sample Sans"));
        font.setPointSize(10);
        const QFont codeFont(QStringLiteral("Courier New"));
        const QVariantMap colors{{"link", QColor("#112233")},
                                 {"comment", QColor("#445566")},
                                 {"keyword", QColor("#778899")},
                                 {"number", QColor("#aabbcc")}};
        const auto html = [&] {
            QString result;
            QMetaObject::invokeMethod(
                markdown, "html", Q_RETURN_ARG(QString, result),
                Q_ARG(QString, SAMPLE), Q_ARG(QFont, font),
                Q_ARG(QFont, codeFont), Q_ARG(QVariantMap, colors),
                Q_ARG(qreal, 12.0), Q_ARG(qreal, 20.0));
            // The code font is written as the family the system matched.
            return result.replace('\'' + QFontInfo(codeFont).family() + '\'',
                                  QStringLiteral("'CodeFamily'"));
        };

        // The first call only asks for the colours of the code.
        QSignalSpy coloured(markdown, SIGNAL(revisionChanged()));
        html();
        QVERIFY(!coloured.isEmpty() || coloured.wait(TIMEOUT_MS));

        QFile expected(QStringLiteral(EXPECTED_HTML));
        QVERIFY(expected.open(QIODevice::ReadOnly));
        QCOMPARE(html(), QString::fromUtf8(expected.readAll()));
    }
};

QTEST_MAIN(ChatMarkdownTest)
#include "chat_markdown_test.moc"
