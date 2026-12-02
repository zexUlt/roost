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

// Where the backward reader of each source goes on from, when the model has
// dropped lines that the reader has already handed out (the ring filled while
// an older page was on its way, or a truncation freed room after the oldest
// lines were dropped): the cursor goes back to the oldest line the model kept,
// so that the next older page leaves no hole.
struct LogResume {
    enum class Kind : quint8 {
        // Where the reader is is right.
        Keep,
        // Just before the line at (File, Offset), the oldest one of the
        // source the model kept.
        Line,
        // The model kept no line of the source, but dropped some: from the end
        // of the file.
        End,
    };
    struct Cursor {
        Kind What = Kind::Keep;
        FileKey File;
        qint64 Offset = 0;
        // The order key of that line.
        qint64 OrderMs = 0;
    };
    std::array<Cursor, SOURCE_COUNT> Sources;
};

// What the reader hands to the GUI: lines oldest first.
struct LogBatch {
    enum class Type : quint8 {
        // The first page, the newest lines of both files. The GUI starts over
        // with it, also when it comes later: the reader jumped to the end of
        // the files because more than a first page had been written while the
        // log was hidden.
        Initial,
        // A page older than the lines the GUI holds.
        Older,
        // Lines that were appended.
        Live,
    };

    Type Kind = Type::Live;
    std::vector<LogLine> Lines;
    // The files that got shorter and were read again from 0: the lines the GUI
    // has of those files are no longer in them. Lines of another file of the
    // same source (`.1`) stay. Live only.
    std::array<std::vector<FileKey>, SOURCE_COUNT> Truncated;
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
// is read again from 0. A file that was replaced goes on being followed for as
// long as it is `<file>.1`: a window that is still running keeps writing to it.
// Likewise a `<file>.1` that is there at the start (a window rotates the log
// when it starts): it is followed from its last newline, what is before is
// history. While hidden it does not poll or read; when shown again it reads
// what accumulated, unless that is more than SCAN_BUDGET_BYTES: then it starts
// over as at the first start, with an Initial batch of the newest lines.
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
    void LoadOlder(roost::logs::LogFilter filter, int room,
                   roost::logs::LogResume resume);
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
    // Opens the file at the path for both readers.
    void OpenLive(SourceState& state);
    // Takes `<file>.1`, if there is one, as the file that was rotated away,
    // followed from its last newline: what it has before is history.
    void TakeRotated(SourceState& state);
    bool Advance(SourceState& state);
    bool ReadChunk(SourceState& state);
    void Cross(SourceState& state);
    LogBatch Pull(const LogFilter& filter, int goal, int room,
                  LogBatch::Type type);
    void Resume(SourceState& state, const LogResume::Cursor& cursor);
    // Starts over at the end of the files, as at the first start.
    void Restart();

    // The follower of a source.
    void Poll();
    void ReadLive(SourceState& state, std::vector<LogLine>& lines,
                  std::vector<FileKey>& truncated);
    // Reads one file into `lines`, merging by time with what is there: each
    // file is in order, the files of a source are not one after another.
    void ReadFrom(SourceState& state, int fd, qint64& offset,
                  std::vector<LogLine>& lines);
    void ReadOld(SourceState& state, std::vector<LogLine>& lines);
    // Bytes that the files have beyond what was read.
    qint64 Backlog(const SourceState& state) const;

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
Q_DECLARE_METATYPE(roost::logs::LogResume)
