#pragma once

#include <QCache>
#include <QColor>
#include <QJSEngine>
#include <QJSValue>
#include <QList>
#include <QSet>
#include <QString>

#include <array>
#include <memory>
#include <vector>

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
    // and a long line costs more than its length. Second to WATCHDOG_MS, which
    // is what bounds the time: a code under this can still be slow (16 KiB
    // of newlines in a markdown fence take 6 s, 16000 open brackets in a bash
    // one 0.8 s, ordinary 16 KiB of code 15 ms; QJSEngine on macOS).
    static constexpr int MAX_CODE_CHARACTERS = 16384;

    // A run of Prism that lasts longer is interrupted from a thread of its
    // own (QJSEngine::setInterrupted) and the code is left with no colour.
    static constexpr int WATCHDOG_MS = 30;

    // `cacheCost` is the most characters of codes and spans the cache keeps.
    explicit CodeHighlighter(int cacheCost = CACHE_COST);
    ~CodeHighlighter();
    CodeHighlighter(const CodeHighlighter&) = delete;
    CodeHighlighter& operator=(const CodeHighlighter&) = delete;

    // The spans of `code` as `language` (the first word of a fence, any case)
    // or an empty list: an unknown language, a code that is too long, an
    // engine that did not start.
    QList<CodeSpan> Spans(const QString& language, const QString& code);

    // How many times Prism has been run; what the cache saves.
    int JsCalls() const { return JsCalls_; }

    // How many runs of Prism the watchdog has interrupted.
    int Interrupts() const { return Interrupts_; }

private:
    class Watchdog;

    bool Start();
    // One warning in the log for a key.
    void Warn(const QString& key, const QString& text);

    std::unique_ptr<QJSEngine> Engine_;
    std::unique_ptr<Watchdog> Watchdog_;
    QJSValue Spans_;
    bool Failed_ = false;
    int JsCalls_ = 0;
    int Interrupts_ = 0;
    QSet<QString> Warned_;
    QCache<QString, QList<CodeSpan>> Cache_;
};

// Colours the fenced code of `document` that names a language, as the
// character format of the text, which is what toHtml writes out. A block with
// no language or with one that has no grammar is left as it is. `markdown` is
// the text `document` was made of: the document does not tell where one fence
// ends and the next of the same language begins, and the fences of the text do.
void HighlightCodeBlocks(QTextDocument& document, const QString& markdown,
                         CodeHighlighter& highlighter,
                         const CodePalette& palette);

}  // namespace roost::chat
