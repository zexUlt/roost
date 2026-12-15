#pragma once

#include <QCache>
#include <QColor>
#include <QJSEngine>
#include <QJSValue>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThread>

#include <array>
#include <atomic>
#include <deque>
#include <functional>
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
// grammar of a language. One engine, made at the first code to colour; it is
// used by one thread at a time (AsyncHighlighter gives it a thread of its own),
// except Interrupt, Interrupts and JsCalls, which any thread may call. The
// spans of the last codes are kept, as a streamed message is laid out again
// many times.
class CodeHighlighter {
public:
    static constexpr int CACHE_COST = 1 << 20;

    // A code longer than this is not coloured: a long line costs more than
    // its length. Second to WATCHDOG_MS, which is what bounds the time: a code
    // under this can still be slow (16 KiB of newlines in a markdown fence
    // hold the thread for 1.4 s with the watchdog at WATCHDOG_MS, 6.7 s with
    // none; ordinary 16 KiB of code 15 ms; QJSEngine on macOS, Apple silicon).
    static constexpr int MAX_CODE_CHARACTERS = 16384;

    // A run of Prism that lasts longer is interrupted from a thread of its
    // own (QJSEngine::setInterrupted) and the code is left with no colour.
    // It does not stop one RegExp.exec: that runs to its end. It only frees
    // the thread of the engine, so it is far above the time of an ordinary
    // block (15-25 ms): a loaded machine (a sanitizer in CI) must not leave an
    // ordinary block with no colour for good, as that is cached.
    static constexpr int WATCHDOG_MS = 500;

    // Whether `code` of the language `name` (already the first word, lower
    // case) is worth a run: it is not empty and not too long.
    static bool Accepts(const QString& name, const QString& code) {
        return !name.isEmpty() && !code.isEmpty() &&
               code.size() <= MAX_CODE_CHARACTERS;
    }

    // `cacheCost` is the most characters of codes and spans the cache keeps,
    // `watchdogMs` the longest run of Prism (tests make it short).
    explicit CodeHighlighter(int cacheCost = CACHE_COST,
                             int watchdogMs = WATCHDOG_MS);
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

    // From any thread: interrupts the run that is going on and makes every
    // later Spans return at once with no spans and no warning. For a thread
    // that is about to be stopped; there is no way back.
    void Interrupt();

private:
    class Watchdog;

    bool Start();
    // One warning in the log for a key.
    void Warn(const QString& key, const QString& text);

    std::unique_ptr<QJSEngine> Engine_;
    std::unique_ptr<Watchdog> Watchdog_;
    QJSValue Spans_;
    bool Failed_ = false;
    int WatchdogMs_;
    std::atomic<int> JsCalls_ = 0;
    std::atomic<int> Interrupts_ = 0;
    std::atomic<bool> Stopped_ = false;
    // Set once the engine is ready; read by Interrupt from another thread.
    std::atomic<QJSEngine*> Running_ = nullptr;
    QSet<QString> Warned_;
    QCache<QString, QList<CodeSpan>> Cache_;
};

// CodeHighlighter off the GUI thread. Prism may spend a second in one
// RegExp.exec on a code that an agent wrote, and the watchdog does not break
// into that, so the engine lives in a QThread of its own (started at the first
// code to colour) and the GUI thread never waits for it. GUI thread only.
//
// Spans answers at once: the spans from the cache, or none while the code is
// on its way; the job then goes to the thread, one at a time. When the queue
// has run empty, and since the last Done a job gave spans or one was dropped,
// Revision grows and Done is emitted, once, for the caller to ask again. A
// code with no spans (the language has none, the run was interrupted) is
// cached with none and does not come back.
//
// The queue is short and drops what is out of date: a stream makes a longer
// code of the same block at every delta, so a job whose code is the start of a
// later one of the language is dropped, and when the queue is full the oldest
// goes. A job that was dropped for room is asked for again by the Done that
// comes when the queue is empty. The cache keeps the longest code of a block,
// not the prefixes that the stream passed through. A code that ran in a round
// of Done and asks again from the handler of that Done is not run again: a
// cache too small for the codes that are shown would otherwise run them in a
// circle.
class AsyncHighlighter : public QObject {
    Q_OBJECT

public:
    // Jobs waiting for the thread, the running one apart.
    static constexpr size_t MAX_QUEUE = 16;

    // `beforeRun` is a seam for tests: it is called in the thread of the
    // engine before every run of Prism.
    explicit AsyncHighlighter(int cacheCost = CodeHighlighter::CACHE_COST,
                              std::function<void()> beforeRun = {},
                              int watchdogMs = CodeHighlighter::WATCHDOG_MS,
                              QObject* parent = nullptr);
    // Interrupts the run that is going on, stops the thread and waits for it:
    // the wait is the rest of one RegExp.exec at most (1.4 s on the machine of
    // the figures above).
    ~AsyncHighlighter() override;

    QList<CodeSpan> Spans(const QString& language, const QString& code);

    // Grows with every Done.
    int Revision() const { return Revision_; }

    // No job is waiting or running.
    bool Idle() const { return !Busy_ && Queue_.empty(); }

    // Runs of Prism so far (CodeHighlighter::JsCalls).
    int JsCalls() const { return Engine_->JsCalls(); }

signals:
    // The queue is empty and there is something new for the caller: Revision
    // has grown.
    void Done();

private:
    struct Job {
        QString Key;
        QString Language;
        QString Code;
    };

    void Enqueue(Job job);
    void Next();
    void Finish(const QString& key, const QList<CodeSpan>& spans);

    // Cache_ and the queue are those of the GUI thread. The engine is used by
    // the thread of Thread_ alone: Context_ lives there.
    QCache<QString, QList<CodeSpan>> Cache_;
    std::deque<Job> Queue_;
    QString Running_;
    bool Busy_ = false;
    // Since the last Done: a job gave spans, or one was dropped for room.
    bool Changed_ = false;
    // Emitting Done: what is asked for now is asked by its handler.
    bool InDone_ = false;
    // The keys that ran since the queue was last empty without news.
    QSet<QString> Ran_;
    int Revision_ = 0;
    std::function<void()> BeforeRun_;
    std::unique_ptr<CodeHighlighter> Engine_;
    QObject Context_;
    QThread Thread_;
};

// By block number: whether the block is the first non-blank line of a fence of
// the markdown. Empty when the fences of the text and those of the document do
// not add up.
std::vector<bool> FenceStarts(const QTextDocument& document,
                              const QString& markdown);

// Colours the fenced code of `document` that names a language, as the
// character format of the text, which is what toHtml writes out. A block with
// no language or with one that has no grammar is left as it is, and so is one
// that `highlighter` has not coloured yet: it colours it in the background and
// the caller does this again on Done. `markdown` is the text `document` was
// made of: the document does not tell where one fence ends and the next of the
// same language begins, and the fences of the text do.
void HighlightCodeBlocks(QTextDocument& document, const QString& markdown,
                         AsyncHighlighter& highlighter,
                         const CodePalette& palette);

}  // namespace roost::chat
