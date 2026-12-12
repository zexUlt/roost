#include "chat/highlight/code_highlighter.hpp"

#include <QFile>
#include <QLoggingCategory>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QVariant>

#include <algorithm>
#include <vector>

namespace roost::chat {

namespace {

Q_LOGGING_CATEGORY(LogHighlight, "roost.chat.highlight")

// The files of Prism in the order they are run: the core, then a grammar after
// the one it extends. markup comes after javascript, so that Prism does not
// colour the script of a page inside it. v4-source.js comes first: QJSEngine
// writes `\/` of a regular expression as `\\/` in RegExp.prototype.source,
// and Prism makes new regular expressions of the source, so without it a
// `//` comment is taken for an operator and a `/`.
constexpr const char* PRISM_FILES[] = {
    "v4-source.js",
    "components/prism-core.min.js",
    "components/prism-clike.min.js",
    "components/prism-c.min.js",
    "components/prism-cpp.min.js",
    "components/prism-javascript.min.js",
    "components/prism-typescript.min.js",
    "components/prism-python.min.js",
    "components/prism-rust.min.js",
    "components/prism-go.min.js",
    "components/prism-java.min.js",
    "components/prism-bash.min.js",
    "components/prism-json.min.js",
    "components/prism-yaml.min.js",
    "components/prism-markup.min.js",
    "components/prism-css.min.js",
    "components/prism-sql.min.js",
    "components/prism-markdown.js",
    "components/prism-diff.min.js",
    "components/prism-qml.min.js",
};

QString ReadResource(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

// The first word of the info string of a fence: ```cpp title=x is cpp.
QString LanguageName(const QString& info) {
    return info.trimmed().section(QChar(' '), 0, 0).toLower();
}

}  // namespace

bool CodeHighlighter::Start() {
    if (Engine_) {
        return true;
    }
    if (Failed_) {
        return false;
    }
    Failed_ = true;
    auto engine = std::make_unique<QJSEngine>();
    // `manual` keeps the core from looking for a page to colour.
    engine->evaluate(QStringLiteral("var Prism = {manual: true};"));
    for (const char* file : PRISM_FILES) {
        const QString path =
            QStringLiteral(":/roost/chat/prism/") + QLatin1String(file);
        const QJSValue result = engine->evaluate(ReadResource(path), path);
        if (result.isError()) {
            qCWarning(LogHighlight).noquote()
                << "cannot run" << path << ":" << result.toString()
                << "; code in the chat is not coloured";
            return false;
        }
    }
    const QString path = QStringLiteral(":/roost/chat/prism/code_tokens.js");
    const QJSValue spans = engine->evaluate(ReadResource(path), path);
    if (!spans.isCallable()) {
        qCWarning(LogHighlight).noquote()
            << "cannot run" << path << ":" << spans.toString()
            << "; code in the chat is not coloured";
        return false;
    }
    Spans_ = spans;
    Engine_ = std::move(engine);
    Failed_ = false;
    return true;
}

QList<CodeSpan> CodeHighlighter::Spans(const QString& language,
                                       const QString& code) {
    const QString name = LanguageName(language);
    if (name.isEmpty() || code.isEmpty() || code.size() > MAX_CODE_CHARACTERS) {
        return {};
    }
    const QString key = name + QChar(0) + code;
    if (const auto* cached = Cache_.object(key)) {
        return *cached;
    }
    if (!Start()) {
        return {};
    }
    ++JsCalls_;
    const QJSValue result = Spans_.call({QJSValue(code), QJSValue(name)});
    auto spans = std::make_unique<QList<CodeSpan>>();
    if (result.isArray()) {
        const QVariantList flat = result.toVariant().toList();
        spans->reserve(static_cast<qsizetype>(flat.size() / 3));
        for (qsizetype i = 0; i + 2 < flat.size(); i += 3) {
            const int kind = flat[i + 2].toInt();
            if (kind < 0 || kind >= TOKEN_KIND_COUNT) {
                continue;
            }
            spans->append({flat[i].toInt(), flat[i + 1].toInt(),
                           static_cast<ETokenKind>(kind)});
        }
    } else if (result.isError()) {
        qCWarning(LogHighlight).noquote()
            << "Prism failed on a" << name << "code:" << result.toString()
            << "; it is not coloured";
    }
    // An unknown language is cached too: it is asked again at every layout.
    const QList<CodeSpan> copy = *spans;
    const int cost = static_cast<int>(key.size() + 3 * spans->size());
    Cache_.insert(key, spans.release(), cost);
    return copy;
}

void HighlightCodeBlocks(QTextDocument& document, CodeHighlighter& highlighter,
                         const CodePalette& palette) {
    // A fenced block is one text block per line, all with the language.
    struct Line {
        int Position;  // in the document
        int Offset;    // in the code
        int Length;
    };
    QTextCursor cursor(&document);
    QTextBlock block = document.begin();
    while (block.isValid()) {
        const QString language =
            block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage);
        if (language.isEmpty()) {
            block = block.next();
            continue;
        }
        std::vector<Line> lines;
        QString code;
        for (;
             block.isValid() && block.blockFormat().stringProperty(
                                    QTextFormat::BlockCodeLanguage) == language;
             block = block.next()) {
            if (!lines.empty()) {
                code += QChar('\n');
            }
            lines.push_back({block.position(), static_cast<int>(code.size()),
                             static_cast<int>(block.length() - 1)});
            code += block.text();
        }
        for (const CodeSpan& span : highlighter.Spans(language, code)) {
            const QColor color = palette[static_cast<size_t>(span.Kind)];
            if (!color.isValid()) {
                continue;
            }
            QTextCharFormat format;
            format.setForeground(color);
            // A span may cover several lines: each gets its part.
            for (const Line& line : lines) {
                const int from = std::max(span.Start, line.Offset);
                const int to = std::min(span.Start + span.Length,
                                        line.Offset + line.Length);
                if (from >= to) {
                    continue;
                }
                cursor.setPosition(line.Position + from - line.Offset);
                cursor.setPosition(line.Position + to - line.Offset,
                                   QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(format);
            }
        }
    }
}

}  // namespace roost::chat
