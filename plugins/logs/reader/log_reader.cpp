#include "logs/reader/log_reader.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QThread>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>

namespace roost::logs {

namespace {

using FileId = FileKey;

// A file as the system knows it: a rotation is another one at the same path.
FileId IdOf(const struct stat& info) {
    return {static_cast<quint64>(info.st_dev),
            static_cast<quint64>(info.st_ino)};
}

int OpenFile(const QString& path) {
    int fd = -1;
    do {
        fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

// The file with the identity `id`: the one at `path`, or what became of it,
// `<path>.1`. -1 if neither is it.
int OpenById(const QString& path, const FileId& id) {
    for (const QString& candidate : {path, path + QStringLiteral(".1")}) {
        const int fd = OpenFile(candidate);
        if (fd < 0) {
            continue;
        }
        struct stat info{};
        if (::fstat(fd, &info) == 0 && IdOf(info) == id) {
            return fd;
        }
        ::close(fd);
    }
    return -1;
}

// Reads exactly `count` bytes at `offset`; false if the file is shorter or
// fails.
bool ReadAt(int fd, qint64 offset, qint64 count, QByteArray& out) {
    const qsizetype start = out.size();
    out.resize(start + count);
    qint64 done = 0;
    while (done < count) {
        const ssize_t got = ::pread(fd, out.data() + start + done,
                                    static_cast<size_t>(count - done),
                                    static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            out.resize(start);
            return false;
        }
        done += got;
    }
    return true;
}

// Where the complete lines of the file end: just after its last newline, 0 if
// it has none. -1 if it cannot be read.
qint64 EndOfLastLine(int fd, qint64 size, qsizetype chunk) {
    QByteArray block;
    qint64 end = size;
    while (end > 0) {
        const qint64 count = std::min<qint64>(chunk, end);
        block.clear();
        if (!ReadAt(fd, end - count, count, block)) {
            return -1;
        }
        const qsizetype newline = block.lastIndexOf('\n');
        if (newline >= 0) {
            return end - count + newline + 1;
        }
        end -= count;
    }
    return 0;
}

// Lines in [0, end) of `buffer`, split at newlines, without the empty ones.
template <typename TFn>
void ForEachLine(const QByteArray& buffer, qsizetype end, TFn&& fn) {
    qsizetype from = 0;
    while (from < end) {
        qsizetype to = buffer.indexOf('\n', from);
        if (to < 0 || to > end) {
            to = end;
        }
        if (to > from) {
            fn(QByteArrayView(buffer).sliced(from, to - from));
        }
        from = to + 1;
    }
}

}  // namespace

// One of the files with the state of its two readers.
struct LogReader::SourceState {
    // A file the backward reader is in: [Pos, Pos + Pending.size()) of it is
    // read and not yet handed out; Pending ends with a newline or is empty.
    struct Segment {
        FileId Id;
        qint64 Pos = 0;
        QByteArray Pending;
        // The file at the path, not its `.1`.
        bool Main = false;
        // Its last line may lack a newline: it is complete, the file is closed.
        bool CompleteTail = false;
    };

    Source Id = Source::Roost;
    QString Path;

    // The backward reader.
    std::optional<Segment> Seg;
    std::optional<LogLine> Head;
    bool Crossed = false;
    // The time of the newest timed line handed out: a raw line stands with it.
    qint64 NewerMs = std::numeric_limits<qint64>::max();

    // The follower.
    int Fd = -1;
    FileId LiveId;
    qint64 Offset = 0;
    // The file that was at the path before a rotation, while it is `.1`: a
    // window that is still running keeps writing to it.
    int OldFd = -1;
    FileId OldId;
    qint64 OldOffset = 0;

    void CloseOld() {
        if (OldFd >= 0) {
            ::close(OldFd);
            OldFd = -1;
        }
    }
    void CloseLive() {
        if (Fd >= 0) {
            ::close(Fd);
            Fd = -1;
        }
    }

    ~SourceState() {
        CloseLive();
        CloseOld();
    }
};

LogReader::LogReader(LogReaderOptions options, QObject* parent)
    : QObject(parent),
      Options_(std::move(options)),
      PollTimer_(this),
      SendTimer_(this) {
    for (int i = 0; i < SOURCE_COUNT; ++i) {
        Sources_[i] = std::make_unique<SourceState>();
        Sources_[i]->Id = static_cast<Source>(i);
        Sources_[i]->Path = QDir(Options_.Directory)
                                .filePath(QString::fromLatin1(
                                    SourceFileName(static_cast<Source>(i))));
    }
    PollTimer_.setTimerType(Qt::PreciseTimer);
    PollTimer_.setInterval(Options_.PollMs);
    connect(&PollTimer_, &QTimer::timeout, this, &LogReader::Poll);
    SendTimer_.setSingleShot(true);
    SendTimer_.setTimerType(Qt::PreciseTimer);
    connect(&SendTimer_, &QTimer::timeout, this, &LogReader::TrySend);
}

LogReader::~LogReader() = default;

void LogReader::Start(bool shown) {
    if (Started_) {
        return;
    }
    Started_ = true;
    Shown_ = shown;
    for (auto& state : Sources_) {
        PrepareLive(*state);
    }
    LogBatch first = Pull(Options_.MaxLines);
    if (Interrupted()) {
        // The model is going away: nothing is read or sent any more.
        return;
    }
    Enqueue(std::move(first));
    if (Shown_) {
        PollTimer_.start();
    }
    Polling_ = PollTimer_.isActive();
}

void LogReader::SetShown(bool shown) {
    if (shown == Shown_) {
        return;
    }
    Shown_ = shown;
    if (!Started_) {
        return;
    }
    if (shown) {
        qint64 backlog = 0;
        for (const auto& state : Sources_) {
            backlog += Backlog(*state);
        }
        if (backlog > Options_.ResetBacklogBytes) {
            // More came while hidden than is read through.
            Restart();
            emit Polled();
        } else {
            Poll();
        }
        PollTimer_.start();
    } else {
        PollTimer_.stop();
    }
    Polling_ = PollTimer_.isActive();
}

void LogReader::Acknowledge() {
    InFlight_ = false;
    TrySend();
}

// What the files of the source have that was not read: the follower's file
// beyond its offset, the file that was rotated away beyond its own, and a new
// file at the path.
qint64 LogReader::Backlog(const SourceState& state) const {
    const auto beyond = [](int fd, qint64 offset) -> qint64 {
        struct stat info{};
        if (fd < 0 || ::fstat(fd, &info) != 0) {
            return 0;
        }
        return std::max<qint64>(0, info.st_size - offset);
    };
    qint64 total =
        beyond(state.Fd, state.Offset) + beyond(state.OldFd, state.OldOffset);
    struct stat path{};
    if (::stat(QFile::encodeName(state.Path).constData(), &path) == 0 &&
        (state.Fd < 0 || IdOf(path) != state.LiveId)) {
        total += path.st_size;
    }
    return total;
}

// Starts over as at the first start: the files are looked at again from their
// ends and the newest lines go out as an Initial batch, which the GUI takes
// instead of what it has.
void LogReader::Restart() {
    for (auto& state : Sources_) {
        state->CloseLive();
        state->CloseOld();
        state->Offset = 0;
        PrepareLive(*state);
    }
    LogBatch batch = Pull(Options_.MaxLines);
    if (!Interrupted()) {
        Enqueue(std::move(batch));
    }
}

void LogReader::PrepareLive(SourceState& state) {
    OpenLive(state);
    TakeRotated(state);
}

// Takes `<file>.1` as the file that was rotated away, if it is there and is
// not the open file: a window rotates the log when it starts, so the file that
// an older window still writes to is `.1` from the first poll. Its complete
// lines are history, the backward reader gets them; the follower starts after
// them.
void LogReader::TakeRotated(SourceState& state) {
    state.CloseOld();
    const int fd = OpenFile(state.Path + QStringLiteral(".1"));
    if (fd < 0) {
        return;
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0 ||
        (state.Fd >= 0 && IdOf(info) == state.LiveId)) {
        ::close(fd);
        return;
    }
    const qint64 end = EndOfLastLine(fd, info.st_size, Options_.ChunkBytes);
    if (end < 0) {
        ::close(fd);
        return;
    }
    state.OldFd = fd;
    state.OldId = IdOf(info);
    state.OldOffset = end;
}

// Opens the file for both readers and finds where its complete lines end.
// What follows the last newline is a line still being written: the follower
// starts there.
void LogReader::OpenLive(SourceState& state) {
    const int fd = OpenFile(state.Path);
    if (fd < 0) {
        return;
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        ::close(fd);
        return;
    }
    state.Fd = fd;
    state.LiveId = IdOf(info);
    SourceState::Segment segment;
    segment.Id = state.LiveId;
    segment.Pos = info.st_size;
    segment.Main = true;
    state.Seg = std::move(segment);
    while (state.Seg->Pos > 0 && !state.Seg->Pending.contains('\n')) {
        if (Interrupted() || !ReadChunk(state)) {
            break;
        }
    }
    SourceState::Segment& live = *state.Seg;
    live.Pending.truncate(live.Pending.lastIndexOf('\n') + 1);
    state.Offset = live.Pos + live.Pending.size();
}

// Takes the next older line of the source into Head. False when there is none.
bool LogReader::Advance(SourceState& state) {
    while (state.Seg) {
        if (Interrupted()) {
            return false;
        }
        SourceState::Segment& segment = *state.Seg;
        const qsizetype end = segment.Pending.size() - 1;
        if (end >= 0) {
            const qsizetype before =
                end > 0 ? segment.Pending.lastIndexOf('\n', end - 1) : -1;
            if (before >= 0 || segment.Pos == 0) {
                const QByteArray line =
                    segment.Pending.mid(before + 1, end - before - 1);
                segment.Pending.truncate(before + 1);
                if (line.isEmpty()) {
                    continue;
                }
                LogLine parsed = ParseLogLine(line, state.Id);
                parsed.File = segment.Id;
                if (parsed.Severity == Level::None) {
                    parsed.OrderMs = state.NewerMs;
                } else {
                    state.NewerMs = parsed.TimeMs;
                }
                state.Head = std::move(parsed);
                return true;
            }
        }
        if (segment.Pos > 0) {
            ReadChunk(state);
        } else {
            Cross(state);
        }
    }
    return false;
}

// Reads the block before what the segment has, onto the front of Pending.
bool LogReader::ReadChunk(SourceState& state) {
    SourceState::Segment& segment = *state.Seg;
    const qint64 count = std::min<qint64>(Options_.ChunkBytes, segment.Pos);
    const int fd = OpenById(state.Path, segment.Id);
    QByteArray block;
    const bool ok = fd >= 0 && ReadAt(fd, segment.Pos - count, count, block);
    if (fd >= 0) {
        ::close(fd);
    }
    if (!ok) {
        // The file is gone (a second rotation took `.1`): what is before the
        // first newline of what we have is the tail of a line we cannot read.
        segment.Pos = 0;
        segment.Pending.remove(0, segment.Pending.indexOf('\n') + 1);
        return false;
    }
    CountBlock(count);
    if (segment.CompleteTail) {
        segment.CompleteTail = false;
        if (block.back() != '\n') {
            block.append('\n');
        }
    }
    segment.Pos -= count;
    segment.Pending.prepend(block);
    return true;
}

// The segment has no more lines: from the file at the path go on into `.1`,
// unless that is the same file (the path was rotated under us), else stop.
//
// `.1` is read to its very end, also the last line that has no newline
// (CompleteTail). If a writer of `.1` is alive and finishes that line later,
// the follower (TakeRotated, from the last newline) reads it again: it comes
// twice. That is kept on purpose. A reader cannot tell a live writer of `.1`
// from a dead one (the writers hold no lock, and what has the file open is not
// something the process can ask on both platforms), and starting history at
// the follower's position would lose the last line of a writer that crashed in
// the middle of it for good; a duplicate is better than a loss.
void LogReader::Cross(SourceState& state) {
    const bool cross = state.Seg->Main && !state.Crossed;
    const FileId id = state.Seg->Id;
    state.Seg.reset();
    if (!cross) {
        return;
    }
    state.Crossed = true;
    const int fd = OpenFile(state.Path + QStringLiteral(".1"));
    if (fd < 0) {
        return;
    }
    struct stat info{};
    if (::fstat(fd, &info) == 0 && IdOf(info) != id) {
        SourceState::Segment segment;
        segment.Id = IdOf(info);
        segment.Pos = info.st_size;
        segment.CompleteTail = true;
        state.Seg = std::move(segment);
    }
    ::close(fd);
}

bool LogReader::Interrupted() {
    return QThread::currentThread()->isInterruptionRequested();
}

void LogReader::CountBlock(qint64 count) {
    const quint64 total = BytesRead_.fetch_add(static_cast<quint64>(count),
                                               std::memory_order_relaxed) +
                          static_cast<quint64>(count);
    if (Options_.OnBlock) {
        Options_.OnBlock(total);
    }
}

// The newest lines of both files, newest first from whichever file has the
// newer one, until `room` lines or MaxTextBytes of text are collected, or the
// files start, or the thread is asked to stop. Then the backward readers are
// done: nothing older is read again.
LogBatch LogReader::Pull(int room) {
    LogBatch batch;
    batch.Kind = LogBatch::Type::Initial;
    qint64 bytes = 0;
    while (static_cast<int>(batch.Lines.size()) < room && !Interrupted()) {
        SourceState* best = nullptr;
        for (auto& state : Sources_) {
            if (!state->Head && state->Seg) {
                Advance(*state);
            }
            if (state->Head && (best == nullptr ||
                                state->Head->OrderMs >= best->Head->OrderMs)) {
                best = state.get();
            }
        }
        if (best == nullptr) {
            break;
        }
        // A line over the whole bound is cut, not the end of the batch: the
        // newest line must show.
        CutToBytes(*best->Head, Options_.MaxTextBytes);
        const qint64 weight = TextBytes(*best->Head);
        if (bytes + weight > Options_.MaxTextBytes) {
            break;
        }
        bytes += weight;
        batch.Lines.push_back(std::move(*best->Head));
        best->Head.reset();
    }
    std::ranges::reverse(batch.Lines);
    for (auto& state : Sources_) {
        state->Seg.reset();
        state->Head.reset();
        state->Crossed = false;
        state->NewerMs = std::numeric_limits<qint64>::max();
    }
    return batch;
}

void LogReader::Poll() {
    Polls_.fetch_add(1, std::memory_order_relaxed);
    std::array<std::vector<LogLine>, SOURCE_COUNT> read;
    LogBatch batch;
    bool any = false;
    for (int i = 0; i < SOURCE_COUNT; ++i) {
        ReadLive(*Sources_[i], read[i], batch.Truncated[i]);
        any = any || !batch.Truncated[i].empty() || !read[i].empty();
    }
    if (any) {
        std::ranges::merge(read[0], read[1], std::back_inserter(batch.Lines),
                           [](const LogLine& a, const LogLine& b) {
                               return a.OrderMs < b.OrderMs;
                           });
        TrimToRing(batch.Lines, static_cast<size_t>(Options_.MaxLines),
                   Options_.MaxTextBytes);
        Enqueue(std::move(batch));
    }
    emit Polled();
}

// New lines of the source, by time: what the file that was rotated away has
// beyond its offset, what the open file has beyond Offset, then, if the path
// leads to another file (a rotation), that one from 0. The lines of each file
// are in order, the files together are merged (what the old window writes to
// `.1` is newer than the start of the new file).
void LogReader::ReadLive(SourceState& state, std::vector<LogLine>& lines,
                         std::vector<FileKey>& truncated) {
    ReadOld(state, lines);
    if (state.Fd >= 0) {
        // The path is looked at before the old file is read to its end, so
        // that what was written to it before the rotation is not lost.
        struct stat path{};
        const bool moved =
            ::stat(QFile::encodeName(state.Path).constData(), &path) == 0 &&
            IdOf(path) != state.LiveId;
        struct stat info{};
        if (::fstat(state.Fd, &info) == 0 && info.st_size < state.Offset) {
            // Not a rotation: the same file got shorter. Read it again.
            state.Offset = 0;
            truncated.push_back(state.LiveId);
        }
        ReadFrom(state, state.Fd, state.Offset, lines);
        if (!moved) {
            return;
        }
        // The file is `.1` now, and whoever writes to it goes on: keep it,
        // instead of an older one, for as long as it is there.
        state.CloseOld();
        const int renamed = OpenFile(state.Path + QStringLiteral(".1"));
        struct stat rotated{};
        const bool isRotated = renamed >= 0 &&
                               ::fstat(renamed, &rotated) == 0 &&
                               IdOf(rotated) == state.LiveId;
        if (renamed >= 0) {
            ::close(renamed);
        }
        if (isRotated) {
            state.OldFd = state.Fd;
            state.OldId = state.LiveId;
            state.OldOffset = state.Offset;
        } else {
            ::close(state.Fd);
        }
        state.Fd = -1;
    }
    const int fd = OpenFile(state.Path);
    if (fd < 0) {
        return;
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        ::close(fd);
        return;
    }
    state.Fd = fd;
    state.LiveId = IdOf(info);
    state.Offset = 0;
    ReadFrom(state, fd, state.Offset, lines);
}

// The file that was rotated away: what it has beyond its offset, and let it go
// once `.1` is another file or none.
void LogReader::ReadOld(SourceState& state, std::vector<LogLine>& lines) {
    if (state.OldFd < 0) {
        return;
    }
    ReadFrom(state, state.OldFd, state.OldOffset, lines);
    const int rotated = OpenFile(state.Path + QStringLiteral(".1"));
    struct stat info{};
    const bool still = rotated >= 0 && ::fstat(rotated, &info) == 0 &&
                       IdOf(info) == state.OldId;
    if (rotated >= 0) {
        ::close(rotated);
    }
    if (!still) {
        state.CloseOld();
    }
}

// Reads from `offset` to the last newline of what the file has now.
void LogReader::ReadFrom(SourceState& state, int fd, qint64& offset,
                         std::vector<LogLine>& lines) {
    struct stat info{};
    if (::fstat(fd, &info) != 0 || info.st_size <= offset) {
        return;
    }
    const qint64 size = info.st_size;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    std::vector<LogLine> run;
    qint64 runBytes = 0;
    QByteArray buffer;
    qint64 position = offset;
    while (position < size) {
        const qint64 count =
            std::min<qint64>(Options_.ChunkBytes, size - position);
        if (!ReadAt(fd, position, count, buffer)) {
            break;
        }
        CountBlock(count);
        position += count;
        const qsizetype end = buffer.lastIndexOf('\n') + 1;
        ForEachLine(buffer, end, [&](QByteArrayView line) {
            LogLine parsed = ParseLogLine(line, state.Id);
            parsed.File = IdOf(info);
            if (parsed.Severity == Level::None) {
                parsed.OrderMs = now;
            }
            runBytes += TextBytes(parsed);
            run.push_back(std::move(parsed));
        });
        offset += end;
        buffer.remove(0, end);
        // A flood keeps only what the model would keep: the run is cut to the
        // ring when it holds twice that, so the memory of a read is bounded
        // by the ring and not by the size of the file.
        if (run.size() > static_cast<size_t>(Options_.MaxLines) * 2 ||
            runBytes > Options_.MaxTextBytes * 2) {
            TrimToRing(run, static_cast<size_t>(Options_.MaxLines),
                       Options_.MaxTextBytes);
            runBytes = 0;
            for (const LogLine& line : run) {
                runBytes += TextBytes(line);
            }
        }
        qint64 peak = PeakRunBytes_.load(std::memory_order_relaxed);
        while (runBytes > peak &&
               !PeakRunBytes_.compare_exchange_weak(
                   peak, runBytes, std::memory_order_relaxed)) {
        }
    }
    // This file's lines are in order and so are those already in `lines`
    // (another file's): merge, stable, so equal times keep their order.
    const auto middle = static_cast<std::ptrdiff_t>(lines.size());
    lines.insert(lines.end(), std::make_move_iterator(run.begin()),
                 std::make_move_iterator(run.end()));
    std::ranges::inplace_merge(lines, lines.begin() + middle,
                               [](const LogLine& a, const LogLine& b) {
                                   return a.OrderMs < b.OrderMs;
                               });
    TrimToRing(lines, static_cast<size_t>(Options_.MaxLines),
               Options_.MaxTextBytes);
}

void LogReader::Enqueue(LogBatch batch) {
    if (batch.Kind == LogBatch::Type::Live && !Outbox_.empty() &&
        Outbox_.back().Kind == LogBatch::Type::Live) {
        LogBatch& waiting = Outbox_.back();
        for (int i = 0; i < SOURCE_COUNT; ++i) {
            for (const FileKey& file : batch.Truncated[i]) {
                // What waits of that file is not in it any more; what waits of
                // the source's other file (`.1`) is.
                std::erase_if(waiting.Lines, [i, &file](const LogLine& line) {
                    return static_cast<int>(line.Origin) == i &&
                           line.File == file;
                });
                waiting.Truncated[i].push_back(file);
            }
        }
        waiting.Lines.insert(waiting.Lines.end(),
                             std::make_move_iterator(batch.Lines.begin()),
                             std::make_move_iterator(batch.Lines.end()));
        TrimToRing(waiting.Lines, static_cast<size_t>(Options_.MaxLines),
                   Options_.MaxTextBytes);
    } else {
        Outbox_.push_back(std::move(batch));
    }
    TrySend();
}

void LogReader::TrySend() {
    if (InFlight_ || Outbox_.empty()) {
        return;
    }
    if (LastSend_.isValid()) {
        const qint64 wait = Options_.BatchMs - LastSend_.elapsed();
        if (wait > 0) {
            SendTimer_.start(static_cast<int>(wait));
            return;
        }
    }
    SendTimer_.stop();
    LogBatch batch = std::move(Outbox_.front());
    Outbox_.pop_front();
    batch.BytesRead = BytesRead();
    LastSend_.start();
    InFlight_ = true;
    emit BatchReady(std::move(batch));
}

}  // namespace roost::logs
