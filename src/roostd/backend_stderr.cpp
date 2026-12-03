#include "roostd/backend_stderr.hpp"

#include <QMessageLogger>

#include <utility>

#include "core/log_handler.hpp"

namespace roost {

StderrLine ParseStderrLine(QByteArrayView line) {
    StderrLine parsed;
    if (line.size() >= 3 && line[0] == '<' && line[2] == '>' &&
        line[1] >= '0' && line[1] <= '7') {
        switch (line[1]) {
            case '0':
            case '1':
            case '2':
            case '3':
                parsed.Level = EStderrLevel::Critical;
                break;
            case '4':
                parsed.Level = EStderrLevel::Warning;
                break;
            case '7':
                parsed.Level = EStderrLevel::Debug;
                break;
            default:
                parsed.Level = EStderrLevel::Info;
                break;
        }
        line = line.sliced(3);
    }
    parsed.Text = line.toByteArray();
    return parsed;
}

// The category is Info and above by default, as that of the records of native
// plugins (sdk_host::Host): a debugging line is written only when
// QT_LOGGING_RULES ask for it.
BackendStderr::BackendStderr(const QString& pluginId, QObject* parent)
    : QObject(parent),
      CategoryName_(PluginLogCategory(pluginId)),
      Category_(CategoryName_.constData(), QtInfoMsg) {
    WindowTimer_.setSingleShot(true);
    WindowTimer_.setInterval(WINDOW);
    connect(&WindowTimer_, &QTimer::timeout, this, [this] {
        ReportDropped();
        Lines_ = 0;
    });
}

void BackendStderr::Feed(const QByteArray& bytes) {
    QByteArray data = bytes;
    if (Skipping_) {
        const qsizetype end = data.indexOf('\n');
        if (end < 0) {
            return;
        }
        data.remove(0, end + 1);
        Skipping_ = false;
    }
    Buffer_.append(data);
    qsizetype start = 0;
    for (qsizetype end = Buffer_.indexOf('\n', start); end >= 0;
         end = Buffer_.indexOf('\n', start)) {
        Line(Buffer_.sliced(start, end - start));
        start = end + 1;
    }
    Buffer_.remove(0, start);
    if (Buffer_.size() > MAX_LINE_BYTES) {
        // No newline in sight: the line is cut here, and what comes up to its
        // newline is not kept.
        Line(std::exchange(Buffer_, {}));
        Skipping_ = true;
    }
}

void BackendStderr::Finish() {
    if (!Buffer_.isEmpty()) {
        Line(std::exchange(Buffer_, {}));
    }
    Skipping_ = false;
    WindowTimer_.stop();
    ReportDropped();
    Lines_ = 0;
}

void BackendStderr::Line(QByteArray line) {
    if (line.endsWith('\r')) {
        line.chop(1);
    }
    const bool cut = line.size() > MAX_LINE_BYTES;
    if (cut) {
        line.truncate(MAX_LINE_BYTES);
    }
    StderrLine parsed = ParseStderrLine(line);
    if (cut) {
        parsed.Text.append(CUT_MARK);
    }
    if (parsed.Text.trimmed().isEmpty()) {
        return;
    }
    if (!WindowTimer_.isActive()) {
        Lines_ = 0;
        WindowTimer_.start();
    }
    if (Lines_ >= MAX_LINES_PER_WINDOW) {
        ++Dropped_;
        return;
    }
    ++Lines_;
    Write(parsed);
}

void BackendStderr::Write(const StderrLine& line) {
    const QString text = QString::fromUtf8(line.Text);
    QMessageLogger logger(nullptr, 0, nullptr, Category_.categoryName());
    switch (line.Level) {
        case EStderrLevel::Debug:
            if (Category_.isDebugEnabled()) {
                logger.debug().noquote() << text;
            }
            break;
        case EStderrLevel::Info:
            if (Category_.isInfoEnabled()) {
                logger.info().noquote() << text;
            }
            break;
        case EStderrLevel::Warning:
            if (Category_.isWarningEnabled()) {
                logger.warning().noquote() << text;
            }
            break;
        case EStderrLevel::Critical:
            if (Category_.isCriticalEnabled()) {
                logger.critical().noquote() << text;
            }
            break;
    }
}

void BackendStderr::ReportDropped() {
    if (Dropped_ == 0) {
        return;
    }
    const qint64 dropped = std::exchange(Dropped_, 0);
    if (Category_.isWarningEnabled()) {
        QMessageLogger(nullptr, 0, nullptr, Category_.categoryName())
                .warning()
                .noquote()
            << QStringLiteral(
                   "%1 lines dropped: more than %2 lines in %3 ms on stderr")
                   .arg(dropped)
                   .arg(MAX_LINES_PER_WINDOW)
                   .arg(WINDOW.count());
    }
}

}  // namespace roost
