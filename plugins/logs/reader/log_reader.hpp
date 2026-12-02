#pragma once

#include <QElapsedTimer>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtTypes>

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <vector>

#include "logs/model/log_line.hpp"

namespace roost::logs {

// The numbers of the log reader and its model (docs/design/09-budgets.md).
inline constexpr qsizetype CHUNK_BYTES = 64 * 1024;
inline constexpr int PAGE_LINES = 500;
inline constexpr qint64 SCAN_BUDGET_BYTES = 8 * 1024 * 1024;
inline constexpr int POLL_MS = 250;
inline constexpr int BATCH_MS = 100;
inline constexpr int RING_LINES = 20000;

struct LogReaderOptions {
    // The directory of roost.log and roostd.log.
    QString Directory;
    qsizetype ChunkBytes = CHUNK_BYTES;
    // The lines of the first page, and of each page of older lines that match
    // the filter, of both files together.
    int PageLines = PAGE_LINES;
    // What one step of loading older lines scans, of both files together.
    qint64 ScanBudgetBytes = SCAN_BUDGET_BYTES;
    int PollMs = POLL_MS;
    int BatchMs = BATCH_MS;
    // A batch of new lines is cut to the newest of them.
    int MaxLines = RING_LINES;
};

// What the reader hands to the GUI: lines oldest first.
struct LogBatch {
    enum class Type : quint8 {
        // The first page, the newest lines of both files.
        Initial,
        // A page older than the lines the GUI holds.
        Older,
        // Lines that were appended.
        Live,
    };

    Type Kind = Type::Live;
    std::vector<LogLine> Lines;
    // A file that got shorter was read again from 0: the lines the GUI has of
    // that source are no longer in the file. Live only.
    std::array<bool, SOURCE_COUNT> Truncated{};
    // There are lines older than the oldest one handed out. Initial and
    // Older only.
    bool OlderLeft = false;
    // The step ended because it scanned its budget, not because it found
    // enough lines: the GUI offers "load more". Initial and Older only.
    bool BudgetHit = false;
    // Everything the reader has read from the files so far.
    quint64 BytesRead = 0;
};

// Reads roost.log and roostd.log (and `.1` of each) for the log model. It
// lives in a thread of its own (the model's): every slot runs there, and
// BatchReady is queued to the GUI. It reads nothing until Start.
//
// Start reads the newest PAGE_LINES lines of both files together, in blocks
// of CHUNK_BYTES from the end of each, and hands them out as the Initial
// batch. LoadOlder hands out the lines before the ones handed out so far, in
// order of time across both files, crossing into `<file>.1` at offset 0 of a
// file unless that is the same file (inode) as the one read; it scans at most
// SCAN_BUDGET_BYTES, so a filter that matches little stops at the budget with
// BudgetHit instead of reading the history through.
//
// While shown it polls every POLL_MS: fstat, read to the last newline. A file
// that was replaced (another inode at the path: a rotation) is read to the
// end through its descriptor, then the new file from 0; one that got shorter
// is read again from 0. While hidden it does not poll or read.
//
// A batch goes out at most every BATCH_MS, and only one at a time: the next
// waits for Acknowledge, and lines that arrive meanwhile are joined into it.
class LogReader : public QObject {
    Q_OBJECT

public:
    explicit LogReader(LogReaderOptions options, QObject* parent = nullptr);
    ~LogReader() override;

    // Anything read from the files so far; any thread.
    quint64 BytesRead() const noexcept {
        return BytesRead_.load(std::memory_order_relaxed);
    }
    // Whether the poll timer runs; any thread.
    bool Polling() const noexcept {
        return Polling_.load(std::memory_order_relaxed);
    }
    // How many polls ran; any thread.
    quint64 Polls() const noexcept {
        return Polls_.load(std::memory_order_relaxed);
    }

public slots:
    // Loads the first page, then polls when `shown`. Once.
    void Start(bool shown);
    // Polls while shown, once at once, then every POLL_MS.
    void SetShown(bool shown);
    // The next page of older lines: up to PAGE_LINES lines that match the
    // filter, but no more lines than `room` altogether.
    void LoadOlder(roost::logs::LogFilter filter, int room);
    // The GUI has applied the batch it was sent.
    void Acknowledge();
    // Returns when the slots called before it have run; for a call that
    // blocks (Qt::BlockingQueuedConnection).
    void Sync() {}

signals:
    void BatchReady(roost::logs::LogBatch batch);
    // A poll ended (it may have read nothing); for tests.
    void Polled();

private:
    struct SourceState;

    // The backward reader of a source.
    void PrepareLive(SourceState& state);
    bool Advance(SourceState& state);
    bool ReadChunk(SourceState& state);
    void Cross(SourceState& state);
    LogBatch Pull(const LogFilter& filter, int goal, int room,
                  LogBatch::Type type);

    // The follower of a source.
    void Poll();
    void ReadLive(SourceState& state, std::vector<LogLine>& lines,
                  bool& truncated);
    void ReadFrom(SourceState& state, int fd, std::vector<LogLine>& lines);

    void Enqueue(LogBatch batch);
    void TrySend();

    LogReaderOptions Options_;
    std::array<std::unique_ptr<SourceState>, SOURCE_COUNT> Sources_;
    QTimer PollTimer_;
    QTimer SendTimer_;
    QElapsedTimer LastSend_;
    std::deque<LogBatch> Outbox_;
    bool InFlight_ = false;
    bool Started_ = false;
    bool Shown_ = false;
    // Bytes read by the step running now.
    qint64 StepBytes_ = 0;
    std::atomic<quint64> BytesRead_{0};
    std::atomic<quint64> Polls_{0};
    std::atomic<bool> Polling_{false};
};

}  // namespace roost::logs

Q_DECLARE_METATYPE(roost::logs::LogBatch)
Q_DECLARE_METATYPE(roost::logs::LogFilter)
