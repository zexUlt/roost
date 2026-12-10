#pragma once

// What the tests of the log plugin share: lines of the log format, files in a
// temporary directory, and the reader running in a thread of its own.

#include <QList>
#include <QObject>
#include <QString>
#include <QThread>
#include <QtLogging>

#include <atomic>
#include <functional>
#include <memory>

#include "logs/reader/log_reader.hpp"

namespace roost::logs::test {

// The time of the first line of the fixture files, and the step between two.
constexpr qint64 BASE_MS = 1760000000000;
constexpr qint64 STEP_MS = 1000;

// A line as Qt's message pattern writes it, through the formatter of roost
// (FormatLogLine), with the time of now. Installs the pattern.
QByteArray Formatted(QtMsgType type, const char* category, const QString& text);

// A line of the same format with the time of line `n` of the fixture: written
// by hand, so that the order of lines in two files is known.
QByteArray LineAt(int n, char level, const QString& category,
                  const QString& text, int pid = 4242);

// `count` lines from number `first`, "<tag> <number>" in the category
// "test.<tag>", one level per line from D to F in turn; each ends with a
// newline.
QByteArray Numbered(const QString& tag, int first, int count);

// The text of line n of Numbered.
QString TextOf(const QString& tag, int n);

// The text of line n of Long: "<tag> <n> xxx…", `chars` characters.
QString LongTextOf(const QString& tag, int n, int chars);

// Like Numbered, with the level I and a text of `chars` characters each.
QByteArray Long(const QString& tag, int first, int count, int chars);

bool WriteFile(const QString& path, const QByteArray& content);
bool AppendFile(const QString& path, const QByteArray& content);

// The reader in a thread of its own, as the model runs it. Stops the thread
// when it goes.
class RunningReader {
public:
    explicit RunningReader(const LogReaderOptions& options);
    ~RunningReader();

    RunningReader(const RunningReader&) = delete;
    RunningReader& operator=(const RunningReader&) = delete;

    LogReader* operator->() { return Reader_; }
    LogReader& operator*() { return *Reader_; }

    // Returns when the thread has run what was sent to it before.
    void Sync();
    // Asks the thread to stop what it is reading, as the model does when it
    // goes.
    void Interrupt();

private:
    QThread Thread_;
    // Lives in Thread_; deleted by it when it ends.
    LogReader* Reader_;
};

// A barrier inside the first read, for LogReaderOptions::OnBlock: the first
// block that the reader reads makes it wait, in the reader's thread, until that
// thread is asked to stop (QThread::requestInterruption); the later blocks only
// count. `Blocks` is how many it read. The wait has a deadline (10 s) so that a
// reader that is never asked to stop does not hang the test: it then reads on,
// and the test sees the blocks. The hook owns the counters, so that it does not
// touch a barrier that went out of scope when a test returned early while the
// reader's thread still runs.
struct FirstBlockBarrier {
    struct State {
        std::atomic<int> Blocks{0};
        std::atomic<bool> Waiting{false};
    };

    std::shared_ptr<State> Shared{std::make_shared<State>()};
    std::atomic<int>& Blocks{Shared->Blocks};
    std::atomic<bool>& Waiting{Shared->Waiting};

    std::function<void(quint64)> Hook();
};

// The batches of a reader, in the order they came. Acknowledges each one
// unless told not to.
class Collector : public QObject {
    Q_OBJECT

public:
    Collector(LogReader* reader, bool acknowledge);

    const QList<LogBatch>& Batches() const { return Batches_; }
    // The texts of the lines of batch `index`.
    QStringList Texts(int index) const;
    void Acknowledge();
    void Clear() { Batches_.clear(); }

private:
    LogReader* Reader_;
    bool Acknowledge_;
    QList<LogBatch> Batches_;
};

}  // namespace roost::logs::test
