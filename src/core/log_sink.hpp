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
// is "default". The format of roost.log (docs/design/04-protocol.md).
inline constexpr const char* LOG_MESSAGE_PATTERN =
    "%{time yyyy-MM-ddTHH:mm:ss.zzz} pid=%{pid} "
    "%{if-debug}D%{endif}%{if-info}I%{endif}%{if-warning}W%{endif}"
    "%{if-critical}C%{endif}%{if-fatal}F%{endif} "
    "%{if-category}%{category}: %{endif}%{message}";

// Makes LOG_MESSAGE_PATTERN the pattern of this process (qSetMessagePattern),
// for qFormatLogMessage and for Qt's default handler, so stderr gets the same
// line. Qt ignores qSetMessagePattern when QT_MESSAGE_PATTERN is set, so the
// variable is taken out of the environment for the call and put back after it:
// children keep it. Call before the process logs anything else, or Qt has
// already read the variable.
void InstallLogMessagePattern();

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

    LogSink(LogSink&& other) noexcept;
    LogSink& operator=(LogSink&& other) noexcept;
    LogSink(const LogSink&) = delete;
    LogSink& operator=(const LogSink&) = delete;
    ~LogSink();

    // One write() of the line. Any thread. A short or failed write is dropped:
    // logging must not fail the process.
    void Write(const QByteArray& line) const;

private:
    explicit LogSink(int fd) : Fd_(fd) {}

    int Fd_ = -1;
};

// How many warnings (W) and errors (C and F) were logged. Any thread; relaxed
// atomics, a count is not a barrier for anything.
class LogCounter {
public:
    void Count(QtMsgType type) noexcept;

    quint64 Warnings() const noexcept {
        return Warnings_.load(std::memory_order_relaxed);
    }
    quint64 Errors() const noexcept {
        return Errors_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<quint64> Warnings_{0};
    std::atomic<quint64> Errors_{0};
};

}  // namespace roost
