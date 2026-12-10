#include "core/log_sink.hpp"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <thread>
#include <utility>

#include "core/log_file.hpp"

namespace roost {

namespace {

constexpr mode_t LOG_MODE = 0600;
constexpr mode_t DIRECTORY_MODE = 0700;
constexpr const char* PATTERN_VARIABLE = "QT_MESSAGE_PATTERN";

}  // namespace

void InstallLogMessagePattern() {
    const bool wasSet = qEnvironmentVariableIsSet(PATTERN_VARIABLE);
    const QByteArray value = qgetenv(PATTERN_VARIABLE);
    if (wasSet) {
        qunsetenv(PATTERN_VARIABLE);
    }
    qSetMessagePattern(QString::fromLatin1(LOG_MESSAGE_PATTERN));
    if (wasSet) {
        qputenv(PATTERN_VARIABLE, value);
    }
}

bool LogMessagePatternIsInstalled() {
    const QMessageLogContext context("probe", 1, "probe", "roost.probe");
    const QString line =
        qFormatLogMessage(QtWarningMsg, context, QStringLiteral("probe"));
    static const QRegularExpression SHAPE(QStringLiteral(
        R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=\d+ W roost\.probe: probe$)"));
    return SHAPE.match(line).hasMatch();
}

QString EscapeLogText(const QString& text) {
    QString escaped;
    escaped.reserve(text.size());
    for (const QChar c : text) {
        if (c == u'\\') {
            escaped += QLatin1String("\\\\");
        } else if (c == u'\n') {
            escaped += QLatin1String("\\n");
        } else if (c == u'\r') {
            escaped += QLatin1String("\\r");
        } else {
            escaped += c;
        }
    }
    return escaped;
}

QByteArray FormatLogLine(QtMsgType type, const QMessageLogContext& context,
                         const QString& message) {
    QByteArray line =
        qFormatLogMessage(type, context, EscapeLogText(message)).toUtf8();
    line += '\n';
    return line;
}

std::expected<LogSink, QString> LogSink::Open(const QString& path,
                                              qint64 rotateAbove) {
    const QByteArray encoded = QFile::encodeName(path);
    // A process that comes up before roostd has made the directory.
    const QByteArray directory =
        QFile::encodeName(QFileInfo(path).absolutePath());
    if (::mkdir(directory.constData(), DIRECTORY_MODE) != 0 &&
        errno != EEXIST) {
        return std::unexpected(
            QStringLiteral("cannot make %1: %2")
                .arg(QString::fromLocal8Bit(directory),
                     QString::fromLocal8Bit(std::strerror(errno))));
    }
    if (QFileInfo(path).size() > rotateAbove) {
        // Not fatal: the log then just keeps growing.
        (void)RotateLog(path);
    }
    const int fd = ::open(
        encoded.constData(),
        O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, LOG_MODE);
    if (fd < 0) {
        return std::unexpected(
            QStringLiteral("cannot open %1: %2")
                .arg(path, QString::fromLocal8Bit(std::strerror(errno))));
    }
    return LogSink(fd);
}

std::expected<LogSink, QString> LogSink::Duplicate(int fd) {
    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) {
        return std::unexpected(
            QStringLiteral("cannot duplicate descriptor %1: %2")
                .arg(fd)
                .arg(QString::fromLocal8Bit(std::strerror(errno))));
    }
    return LogSink(copy);
}

LogSink::LogSink(LogSink&& other) noexcept
    : Fd_(std::exchange(other.Fd_, -1)) {}

LogSink& LogSink::operator=(LogSink&& other) noexcept {
    if (this != &other) {
        if (Fd_ >= 0) {
            ::close(Fd_);
        }
        Fd_ = std::exchange(other.Fd_, -1);
    }
    return *this;
}

LogSink::~LogSink() {
    if (Fd_ >= 0) {
        ::close(Fd_);
    }
}

void LogSink::Write(const QByteArray& line) const {
    if (Fd_ >= 0) {
        // Only EINTR is retried. A short write is not continued: a second
        // write could land after a line of another process.
        ssize_t written = 0;
        do {
            written = ::write(Fd_, line.constData(),
                              static_cast<size_t>(line.size()));
        } while (written < 0 && errno == EINTR);
    }
}

void LogCounter::Count(QtMsgType type) noexcept {
    switch (type) {
        case QtWarningMsg:
            Warnings_.fetch_add(1, std::memory_order_relaxed);
            break;
        case QtCriticalMsg:
        case QtFatalMsg:
            Errors_.fetch_add(1, std::memory_order_relaxed);
            break;
        case QtDebugMsg:
        case QtInfoMsg:
            return;
    }
    // Sequentially consistent, as RemoveObserver's: a call that is not counted
    // here has not loaded the observer, one that is counted is waited for.
    Notifying_.fetch_add(1);
    if (LogCountObserver* const observer = Observer_.load()) {
        observer->CountsChanged();
    }
    Notifying_.fetch_sub(1);
}

void LogCounter::SetObserver(LogCountObserver* observer) const noexcept {
    Q_ASSERT(observer != nullptr);
    const LogCountObserver* const previous = Observer_.exchange(observer);
    if (previous != nullptr && previous != observer) {
        // Not an assert: the slot is one, and the first one's counts stop, but
        // nothing else is lost.
        qWarning("LogCounter: an observer is replaced by another one");
    }
}

void LogCounter::RemoveObserver(LogCountObserver* observer) const noexcept {
    // Only if the slot is still this observer's: another one may have taken
    // it since, and it is not to be cleared.
    LogCountObserver* expected = observer;
    Observer_.compare_exchange_strong(expected, nullptr);
    // Also when the slot was another's: a call that loaded this observer
    // before the other took the slot may still be inside it.
    while (Notifying_.load() != 0) {
        Waits_.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::yield();
    }
}

}  // namespace roost
