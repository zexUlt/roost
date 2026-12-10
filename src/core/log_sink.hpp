#pragma once

#include <QByteArray>
#include <QString>
#include <QtLogging>
#include <QtTypes>

#include <atomic>
#include <expected>

namespace roost {

// The line of a log record, as Qt's message pattern builds it:
// "2026-11-20T14:05:01.123 pid=12345 W roost.terminal: message". Local time
// with milliseconds, the level D, I, W, C or F, the category left out when it
// is "default". The format of roost.log (design.md §4).
inline constexpr const char* LOG_MESSAGE_PATTERN =
    "%{time yyyy-MM-ddTHH:mm:ss.zzz} pid=%{pid} "
    "%{if-debug}D%{endif}%{if-info}I%{endif}%{if-warning}W%{endif}"
    "%{if-critical}C%{endif}%{if-fatal}F%{endif} "
    "%{if-category}%{category}: %{endif}%{message}";

// Makes LOG_MESSAGE_PATTERN the pattern of this process (qSetMessagePattern),
// for qFormatLogMessage and for Qt's default handler, so stderr gets the same
// line. A QT_MESSAGE_PATTERN of the user therefore does not apply to the
// process's own stderr; the variable stays in the environment and children get
// it. Qt reads the variable once, when it first logs or formats, and ignores
// qSetMessagePattern after that whatever the environment says (and also when
// the variable is set at that moment), so the variable is taken out of the
// environment for the call and put back after it. Call it first thing in
// main(), before the arguments are parsed and before the application object
// exists (Qt may log from the QPA plugins in between), while no other thread
// runs: qunsetenv and qputenv are not safe against threads that read the
// environment. See LogMessagePatternIsInstalled for the check.
void InstallLogMessagePattern();

// Whether the pattern took: formats a probe record and checks the shape of the
// line (time, pid, the level letter, "category: message" at the end). False
// if Qt read the pattern before InstallLogMessagePattern, for example from
// QT_MESSAGE_PATTERN after an earlier message.
bool LogMessagePatternIsInstalled();

// One record is one line: a backslash, a newline and a carriage return in the
// text are written as \\, \n and \r.
QString EscapeLogText(const QString& text);

// The line of a record with the pattern from InstallLogMessagePattern, ending
// in a newline, UTF-8. Only the message is escaped, not the parts of the
// pattern.
QByteArray FormatLogLine(QtMsgType type, const QMessageLogContext& context,
                         const QString& message);

// An append-only log file: roost.log of the window, roostd.log later. Lines
// are appended with one write each, so that processes that log at the same time
// do not cut each other's lines.
class LogSink {
public:
    // The file is moved to `<path>.1` first if it is larger than this.
    static constexpr qint64 ROTATE_ABOVE_BYTES = 1024 * 1024;

    // Rotates `path` if it is larger than `rotateAbove`, then opens it for
    // appending (O_APPEND, mode 0600). A missing directory is made (0700, as
    // roostd makes it). A failed rotation is not an error: the log just grows.
    static std::expected<LogSink, QString> Open(
        const QString& path, qint64 rotateAbove = ROTATE_ABOVE_BYTES);

    // Writes to a copy of `fd` (dup, close-on-exec): the same open file
    // description as the descriptor, so its O_APPEND and its offset apply. For
    // a process whose stderr is its log (roostd after RedirectToLog).
    static std::expected<LogSink, QString> Duplicate(int fd);

    LogSink(LogSink&& other) noexcept;
    LogSink& operator=(LogSink&& other) noexcept;
    LogSink(const LogSink&) = delete;
    LogSink& operator=(const LogSink&) = delete;
    ~LogSink();

    // One write() of the line, repeated only when a signal interrupts it
    // (EINTR). Any thread. One write per line is the contract that keeps lines
    // of processes whole, so a short write is not continued: the line is
    // dropped, as is a failed one. Logging must not fail the process.
    void Write(const QByteArray& line) const;

private:
    explicit LogSink(int fd) : Fd_(fd) {}

    int Fd_ = -1;
};

// What a LogCounter tells when a count has grown.
class LogCountObserver {
public:
    // Called by the thread that logged, from inside the message handler, after
    // each record that moved a count. It may be any thread, so it must be quick
    // and neither block, nor emit a Qt signal, nor log (a record it logs would
    // call it again).
    virtual void CountsChanged() noexcept = 0;

protected:
    ~LogCountObserver() = default;
};

// How many warnings (W) and errors (C and F) were logged. Any thread; relaxed
// atomics, a count is not a barrier for anything.
class LogCounter {
public:
    void Count(QtMsgType type) noexcept;

    // The two reads are not one snapshot: a record may land between them, so
    // a pair may show the newer count of one and the older of the other. That
    // is harmless for counts that only grow and are read for "did anything
    // change": the next read is at least as large in both, and a change that
    // one read missed is the next one's (the observer is told for each).
    quint64 Warnings() const noexcept {
        return Warnings_.load(std::memory_order_relaxed);
    }
    quint64 Errors() const noexcept {
        return Errors_.load(std::memory_order_relaxed);
    }

    // Tells `observer` after every record that moved a count. One observer at
    // a time (a second one takes the slot, with a warning); any thread. The
    // counter is const for those who only read it, the observer is not part of
    // its counts.
    void SetObserver(LogCountObserver* observer) const noexcept;

    // Takes `observer` back, if the slot is still its (one that another has
    // taken since is left), and returns only after every call that was already
    // inside an observer has finished, so `observer` may be destroyed after it.
    void RemoveObserver(LogCountObserver* observer) const noexcept;

    // How many times RemoveObserver has looked at a call still inside an
    // observer and waited for it, in all. A test waits for it to move to know
    // that a RemoveObserver is waiting.
    quint64 ObserverWaits() const noexcept {
        return Waits_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<quint64> Warnings_{0};
    std::atomic<quint64> Errors_{0};
    mutable std::atomic<LogCountObserver*> Observer_{nullptr};
    // The calls to the observer in progress, for RemoveObserver.
    mutable std::atomic<int> Notifying_{0};
    mutable std::atomic<quint64> Waits_{0};
};

}  // namespace roost
