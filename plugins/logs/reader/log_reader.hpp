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
#include <functional>
#include <memory>
#include <vector>

#include "logs/model/log_line.hpp"

namespace roost::logs {

// The numbers of the log reader and its model (design.md §9).
inline constexpr qsizetype CHUNK_BYTES = 64 * 1024;
// What may pile up in the files while the log is hidden before the reader
// starts over instead of reading it through.
inline constexpr qint64 RESET_BACKLOG_BYTES = 8 * 1024 * 1024;
inline constexpr int POLL_MS = 250;
inline constexpr int BATCH_MS = 100;
inline constexpr int RING_LINES = 20000;
// The text the ring may hold, in bytes of QString (TextBytes). Lines are not
// the only bound: a backend's stderr line is up to 64 KiB, and 20 000 of those
// would be gigabytes.
inline constexpr qint64 RING_TEXT_BYTES = 16 * 1024 * 1024;

struct LogReaderOptions {
    // The directory of roost.log and roostd.log.
    QString Directory;
    qsizetype ChunkBytes = CHUNK_BYTES;
    // The bytes the files may gain while hidden, of both together, that are
    // still read through when shown again; more starts the reader over.
    qint64 ResetBacklogBytes = RESET_BACKLOG_BYTES;
    int PollMs = POLL_MS;
    int BatchMs = BATCH_MS;
    // The lines of the Initial batch, and the most of a batch of new lines
    // (cut to the newest of them): the ring of the model.
    int MaxLines = RING_LINES;
    // The most of TextBytes of those lines: whichever of the two bounds is
    // reached first ends the read, and the newest lines are what stays.
    qint64 MaxTextBytes = RING_TEXT_BYTES;
    // Called in the reader's thread after each block read from a file, with
    // what has been read so far. For tests (a barrier inside a long read).
    std::function<void(quint64)> OnBlock;
};

// What the reader hands to the GUI: lines oldest first.
struct LogBatch {
    enum class Type : quint8 {
        // The newest lines of both files, up to MaxLines lines and
        // MaxTextBytes of text. The GUI starts over
        // with it, also when it comes later: the reader started over because
        // more than ResetBacklogBytes had been written while the log was
        // hidden.
        Initial,
        // Lines that were appended.
        Live,
    };

    Type Kind = Type::Live;
    std::vector<LogLine> Lines;
    // The files that got shorter and were read again from 0: the lines the GUI
    // has of those files are no longer in them. Lines of another file of the
    // same source (`.1`) stay. Live only.
    std::array<std::vector<FileKey>, SOURCE_COUNT> Truncated;
    // Everything the reader has read from the files so far.
    quint64 BytesRead = 0;
};

// Reads roost.log and roostd.log (and `.1` of each) for the log model. It
// lives in a thread of its own (the model's): every slot runs there, and
// BatchReady is queued to the GUI. It reads nothing until Start.
//
// Start reads the newest lines of both files together, until MaxLines of them
// or MaxTextBytes of their text are there, or the files start, in blocks of
// CHUNK_BYTES from the end of each, in order of time across both files,
// crossing into `<file>.1` at offset 0 of a file unless that is the same file
// (inode) as the one read; it hands them out as the Initial batch. Nothing
// older is read after that. The read stops between blocks when the thread it
// runs in is asked to interrupt (QThread::requestInterruption), and then hands
// out nothing: the model asks before it waits for the thread.
//
// While shown it polls every POLL_MS: fstat, read to the last newline. A file
// that was replaced (another inode at the path: a rotation) is read to the
// end through its descriptor, then the new file from 0; one that got shorter
// is read again from 0. A file that was replaced goes on being followed for as
// long as it is `<file>.1`: a window that is still running keeps writing to it.
// Likewise a `<file>.1` that is there at the start (a window rotates the log
// when it starts): it is followed from its last newline, what is before is
// history. While hidden it does not poll or read; when shown again it reads
// what accumulated, unless that is more than ResetBacklogBytes: then it starts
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
    // The most TextBytes that one read of a file held before it cut them to the
    // ring (the memory of a read that is not bounded by the ring itself); any
    // thread. For tests.
    qint64 PeakRunBytes() const noexcept {
        return PeakRunBytes_.load(std::memory_order_relaxed);
    }

public slots:
    // Reads the newest lines, then polls when `shown`. Once.
    void Start(bool shown);
    // Polls while shown, once at once, then every POLL_MS.
    void SetShown(bool shown);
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
    // The newest lines of both files (at most `room` of them and
    // MaxTextBytes of text), oldest first; ends the backward readers.
    LogBatch Pull(int room);
    // Whether the thread was asked to stop.
    static bool Interrupted();
    // Counts what a block read, and tells the hook of the options.
    void CountBlock(qint64 count);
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
    std::atomic<quint64> BytesRead_{0};
    std::atomic<quint64> Polls_{0};
    std::atomic<qint64> PeakRunBytes_{0};
    std::atomic<bool> Polling_{false};
};

}  // namespace roost::logs

Q_DECLARE_METATYPE(roost::logs::LogBatch)
