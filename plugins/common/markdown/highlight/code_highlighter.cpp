#include "common/markdown/highlight/code_highlighter.hpp"

#include <QFile>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QVariant>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <numeric>
#include <thread>
#include <vector>

namespace roost::chat {

namespace {

Q_LOGGING_CATEGORY(LogHighlight, "roost.chat.highlight", QtInfoMsg)

// The files of Prism in the order they are run: the core, then a grammar after
// the one it extends. markup comes after javascript, so that Prism does not
// colour the script of a page inside it. v4-source.js comes first: QJSEngine
// writes `\/` of a regular expression as `\\/` in RegExp.prototype.source,
// and Prism makes new regular expressions of the source, so without it a
// `//` comment is taken for an operator and a `/`; it does nothing in an
// engine that has no such fault.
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

// The lines of every fence of a markdown that are not blank, in the order of
// the fences. A scan of the lines, not a parse: a fence may be in a list item
// or a quote, its marker follows their markers. Where it is wrong the caller
// sees that the sum is not that of the document.
std::vector<int> FenceLines(const QString& markdown) {
    static const QRegularExpression OPEN(QStringLiteral(
        R"(^([ \t>]*(?:(?:[-+*]|\d{1,9}[.)])[ \t]+)*)(`{3,}|~{3,})[^`]*$)"));
    std::vector<int> fences;
    QChar mark;
    qsizetype size = 0;
    bool quoted = false;
    int lines = 0;
    for (const QStringView line : QStringView(markdown).split(QChar('\n'))) {
        if (mark.isNull()) {
            const auto match = OPEN.matchView(line);
            // Four spaces (or a tab) before the marks, with no list item or
            // quote, make an indented code and not a fence.
            const QStringView lead = match.capturedView(1);
            const bool indentedCode =
                lead.trimmed().isEmpty() &&
                (lead.contains(QChar('\t')) || lead.size() >= 4);
            if (match.hasMatch() && !indentedCode) {
                mark = match.capturedView(2).front();
                size = match.capturedView(2).size();
                quoted = match.capturedView(1).contains(QChar('>'));
                lines = 0;
            }
            continue;
        }
        QStringView body = line.trimmed();
        while (quoted && body.startsWith(QChar('>'))) {
            body = body.mid(1).trimmed();
        }
        if (body.size() >= size &&
            std::all_of(body.begin(), body.end(),
                        [mark](QChar c) { return c == mark; })) {
            fences.push_back(lines);
            mark = QChar();
        } else if (!body.isEmpty()) {
            ++lines;
        }
    }
    if (!mark.isNull()) {
        fences.push_back(lines);
    }
    return fences;
}

// By block number: whether the block is the first non-blank line of a fence of
// the markdown. Empty when the fences of the text and those of the document do
// not add up, and then the blocks are grouped by the language alone.
std::vector<bool> FenceStarts(const QTextDocument& document,
                              const QString& markdown) {
    const std::vector<int> fences = FenceLines(markdown);
    std::vector<bool> starts(static_cast<size_t>(document.blockCount()));
    size_t next = 0;
    int left = 0;
    int lines = 0;
    for (QTextBlock block = document.begin(); block.isValid();
         block = block.next()) {
        if (!block.blockFormat().hasProperty(QTextFormat::BlockCodeFence) ||
            block.text().trimmed().isEmpty()) {
            continue;
        }
        ++lines;
        if (left == 0) {
            while (next < fences.size() && fences[next] == 0) {
                ++next;
            }
            if (next == fences.size()) {
                return {};
            }
            left = fences[next++];
            starts[static_cast<size_t>(block.blockNumber())] = true;
        }
        --left;
    }
    return lines == std::accumulate(fences.begin(), fences.end(), 0)
               ? starts
               : std::vector<bool>();
}

}  // namespace

// Interrupts the engine when a run lasts longer than the time of Arm. Only
// std primitives: the mutex orders the interrupt against Disarm, so that an
// interrupt is never left set for the run after.
class CodeHighlighter::Watchdog {
public:
    explicit Watchdog(QJSEngine* engine)
        : Engine_(engine), Thread_([this] { Run(); }) {}

    ~Watchdog() {
        {
            const std::lock_guard lock(Mutex_);
            Stop_ = true;
        }
        Changed_.notify_all();
        Thread_.join();
    }

    void Arm(std::chrono::milliseconds limit) {
        {
            const std::lock_guard lock(Mutex_);
            ++Generation_;
            Armed_ = true;
            Fired_ = false;
            Deadline_ = std::chrono::steady_clock::now() + limit;
        }
        Changed_.notify_all();
    }

    // True when the engine was interrupted since Arm; the interrupt is
    // cleared here.
    bool Disarm() {
        const std::lock_guard lock(Mutex_);
        ++Generation_;
        Armed_ = false;
        if (Fired_) {
            Engine_->setInterrupted(false);
        }
        return Fired_;
    }

private:
    void Run() {
        std::unique_lock lock(Mutex_);
        while (!Stop_) {
            Changed_.wait(lock, [this] { return Stop_ || Armed_; });
            if (Stop_) {
                break;
            }
            const auto generation = Generation_;
            const bool changed = Changed_.wait_until(lock, Deadline_, [&] {
                return Stop_ || Generation_ != generation;
            });
            if (!changed) {
                Fired_ = true;
                Armed_ = false;
                Engine_->setInterrupted(true);
            }
        }
    }

    QJSEngine* Engine_;
    std::mutex Mutex_;
    std::condition_variable Changed_;
    std::chrono::steady_clock::time_point Deadline_;
    unsigned Generation_ = 0;
    bool Armed_ = false;
    bool Fired_ = false;
    bool Stop_ = false;
    std::thread Thread_;  // last: it starts when the rest is made
};

CodeHighlighter::CodeHighlighter(int cacheCost, int watchdogMs)
    : WatchdogMs_(watchdogMs), Cache_(cacheCost) {}

CodeHighlighter::~CodeHighlighter() = default;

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
    Watchdog_ = std::make_unique<Watchdog>(Engine_.get());
    Failed_ = false;
    Running_ = Engine_.get();
    return true;
}

void CodeHighlighter::Interrupt() {
    // The flag first: a Spans that publishes the engine after this sees it.
    Stopped_ = true;
    if (QJSEngine* engine = Running_.load()) {
        engine->setInterrupted(true);
    }
}

void CodeHighlighter::Warn(const QString& key, const QString& text) {
    if (!Warned_.contains(key)) {
        Warned_.insert(key);
        qCWarning(LogHighlight).noquote()
            << (text + QStringLiteral("; it is not coloured"));
    }
}

QList<CodeSpan> CodeHighlighter::Spans(const QString& language,
                                       const QString& code) {
    const QString name = LanguageName(language);
    if (!Accepts(name, code) || Stopped_) {
        return {};
    }
    const QString key = name + QChar(0) + code;
    if (const auto* cached = Cache_.object(key)) {
        return *cached;
    }
    if (!Start() || Stopped_) {
        return {};
    }
    ++JsCalls_;
    Watchdog_->Arm(std::chrono::milliseconds(WatchdogMs_));
    const QJSValue result = Spans_.call({QJSValue(code), QJSValue(name)});
    auto spans = std::make_unique<QList<CodeSpan>>();
    const bool fired = Watchdog_->Disarm();
    if (Stopped_) {
        // Interrupted for good: no spans, and the half result is not kept.
        return {};
    }
    if (fired) {
        // Cached with no colour: the same code is not run to the limit again.
        ++Interrupts_;
        Warn(name + QStringLiteral(" interrupted"),
             QStringLiteral("Prism took more than %1 ms on a %2 code")
                 .arg(WatchdogMs_)
                 .arg(name));
    } else if (result.isArray()) {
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
    } else if (result.isError() || result.isNumber()) {
        Warn(name + QStringLiteral(" failed"),
             QStringLiteral("Prism failed on a %1 code: %2")
                 .arg(name, result.toString()));
    }
    // An unknown language is cached too: it is asked again at every layout.
    const QList<CodeSpan> copy = *spans;
    const int cost = static_cast<int>(key.size() + 3 * spans->size());
    Cache_.insert(key, spans.release(), cost);
    return copy;
}

AsyncHighlighter::AsyncHighlighter(int cacheCost,
                                   std::function<void()> beforeRun,
                                   int watchdogMs, QObject* parent)
    : QObject(parent),
      Cache_(cacheCost),
      BeforeRun_(std::move(beforeRun)),
      // No cache of its own: this one is the cache, and the same spans would
      // be kept twice.
      Engine_(std::make_unique<CodeHighlighter>(0, watchdogMs)) {
    Context_.moveToThread(&Thread_);
    // The engine is made in the thread, so it goes in the thread: the signal
    // is sent from there, and a direct connection runs where it is sent.
    connect(
        &Thread_, &QThread::finished, &Context_, [this] { Engine_.reset(); },
        Qt::DirectConnection);
}

AsyncHighlighter::~AsyncHighlighter() {
    Engine_->Interrupt();
    Thread_.quit();
    Thread_.wait();
}

QList<CodeSpan> AsyncHighlighter::Spans(const QString& language,
                                        const QString& code) {
    const QString name = LanguageName(language);
    if (!CodeHighlighter::Accepts(name, code)) {
        return {};
    }
    QString key = name + QChar(0) + code;
    if (const auto* cached = Cache_.object(key)) {
        return *cached;
    }
    // Asked again by the handler of the Done that this code ran for, and not
    // there: the cache is too small for what is shown, and it is not run in
    // a circle.
    if (InDone_ && Ran_.contains(key)) {
        return {};
    }
    Enqueue({std::move(key), name, code});
    return {};
}

void AsyncHighlighter::Enqueue(Job job) {
    if (Busy_ && Running_ == job.Key) {
        return;
    }
    // A longer code of the same block (the stream) takes the place of the
    // shorter ones; the same code is already waiting.
    const bool waiting =
        std::any_of(Queue_.begin(), Queue_.end(),
                    [&job](const Job& other) { return other.Key == job.Key; });
    if (waiting) {
        return;
    }
    std::erase_if(Queue_, [&job](const Job& other) {
        return other.Language == job.Language &&
               job.Code.startsWith(other.Code);
    });
    Queue_.push_back(std::move(job));
    if (Queue_.size() > MAX_QUEUE) {
        Queue_.pop_front();
        // Not run, and nothing else may come to tell the caller to ask again.
        Changed_ = true;
    }
    Next();
}

void AsyncHighlighter::Next() {
    if (Busy_ || Queue_.empty()) {
        return;
    }
    Job job = std::move(Queue_.front());
    Queue_.pop_front();
    Busy_ = true;
    Running_ = job.Key;
    if (!Thread_.isRunning()) {
        Thread_.start();
    }
    // The context lives in the thread, so the call is queued to it, and the
    // answer is queued back: the only things that cross are the job and its
    // spans, by value.
    QMetaObject::invokeMethod(
        &Context_,
        [this, job = std::move(job)] {
            if (BeforeRun_) {
                BeforeRun_();
            }
            QList<CodeSpan> spans = Engine_->Spans(job.Language, job.Code);
            QMetaObject::invokeMethod(
                this,
                [this, key = job.Key, spans = std::move(spans)] {
                    Finish(key, spans);
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void AsyncHighlighter::Finish(const QString& key,
                              const QList<CodeSpan>& spans) {
    Busy_ = false;
    if (!spans.isEmpty()) {
        // A stream caches every prefix of its block: the longer code takes
        // their room.
        for (const QString& other : Cache_.keys()) {
            if (other.size() < key.size() && key.startsWith(other)) {
                Cache_.remove(other);
            }
        }
    }
    const int cost = static_cast<int>(key.size() + 3 * spans.size());
    Cache_.insert(key, new QList<CodeSpan>(spans), cost);
    Ran_.insert(key);
    Changed_ = Changed_ || !spans.isEmpty();
    Next();
    if (Busy_) {
        return;
    }
    // The queue is empty: one Done for all the jobs of the round, not one for
    // each, as the caller lays out every text that is shown again on it.
    if (Changed_) {
        Changed_ = false;
        ++Revision_;
        InDone_ = true;
        emit Done();
        InDone_ = false;
    }
    if (!Busy_) {
        Ran_.clear();
    }
}

void HighlightCodeBlocks(QTextDocument& document, const QString& markdown,
                         AsyncHighlighter& highlighter,
                         const CodePalette& palette) {
    // A fenced block is one text block per line, all with the language.
    struct Line {
        int Position;  // in the document
        int Offset;    // in the code
        int Length;
    };
    const std::vector<bool> starts = FenceStarts(document, markdown);
    // Whether the block opens a fence after the one before it.
    const auto opens = [&starts](const QTextBlock& b) {
        return !starts.empty() && starts[static_cast<size_t>(b.blockNumber())];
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
        for (; block.isValid() &&
               block.blockFormat().stringProperty(
                   QTextFormat::BlockCodeLanguage) == language &&
               (lines.empty() || !opens(block));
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
