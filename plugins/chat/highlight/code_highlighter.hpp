#pragma once

#include <QCache>
#include <QColor>
#include <QJSEngine>
#include <QJSValue>
#include <QList>
#include <QString>

#include <array>
#include <memory>

class QTextDocument;

namespace roost::chat {

// What a token of the code is, for the colour of it. The numbers are those of
// code_tokens.js.
enum class ETokenKind { Comment, Keyword, String, Number, Deleted, Inserted };

inline constexpr int TOKEN_KIND_COUNT = 6;

// One coloured piece of a code: `Start` and `Length` in UTF-16 units of the
// code.
struct CodeSpan {
    int Start = 0;
    int Length = 0;
    ETokenKind Kind = ETokenKind::Comment;
};

// The colour of every kind of token, indexed by ETokenKind; a colour that is
// not valid leaves the kind as it was.
using CodePalette = std::array<QColor, TOKEN_KIND_COUNT>;

// Prism 1.30.0 (third_party/prism) in a QJSEngine: the spans of a code by the
// grammar of a language. One engine, made at the first code to colour; GUI
// thread only, as the engine is not shared between threads. The spans of the
// last codes are kept, as a streamed message is laid out again many times.
class CodeHighlighter {
public:
    static constexpr int CACHE_COST = 1 << 20;

    // A code longer than this is not coloured: Prism runs on the GUI thread
    // and a long line costs more than its length. Measured in QJSEngine: 16 KiB
    // of code take 15 ms, the worst 16 KiB found (16000 open brackets) 50 ms,
    // and the same at 64 KiB 0.4 s.
    static constexpr int MAX_CODE_CHARACTERS = 16384;

    // `cacheCost` is the most characters of codes and spans the cache keeps.
    explicit CodeHighlighter(int cacheCost = CACHE_COST) : Cache_(cacheCost) {}

    // The spans of `code` as `language` (the first word of a fence, any case)
    // or an empty list: an unknown language, a code that is too long, an
    // engine that did not start.
    QList<CodeSpan> Spans(const QString& language, const QString& code);

    // How many times Prism has been run; what the cache saves.
    int JsCalls() const { return JsCalls_; }

private:
    bool Start();

    std::unique_ptr<QJSEngine> Engine_;
    QJSValue Spans_;
    bool Failed_ = false;
    int JsCalls_ = 0;
    QCache<QString, QList<CodeSpan>> Cache_;
};

// Colours the fenced code of `document` that names a language, as the
// character format of the text, which is what toHtml writes out. A block with
// no language or with one that has no grammar is left as it is.
void HighlightCodeBlocks(QTextDocument& document, CodeHighlighter& highlighter,
                         const CodePalette& palette);

}  // namespace roost::chat
