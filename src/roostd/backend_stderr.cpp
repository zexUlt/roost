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
        Bytes_ = 0;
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
    Bytes_ = 0;
}

void BackendStderr::Line(QByteArray line) {
    if (line.endsWith('\r')) {
        line.chop(1);
    }
    const bool cut = line.size() > MAX_LINE_BYTES;
    if (cut) {
        // At a character: not in the middle of a UTF-8 sequence, whose
        // continuation bytes are 10xxxxxx. A sequence has at most 3 of them, so
        // the step back is at most 3 bytes: a line of invalid bytes is not
        // cut shorter than that.
        qsizetype size = MAX_LINE_BYTES;
        for (int back = 0;
             back < 3 && (static_cast<uchar>(line[size]) & 0xC0) == 0x80;
             ++back) {
            --size;
        }
        line.truncate(size);
    }
    StderrLine parsed = ParseStderrLine(line);
    if (cut) {
        parsed.Text.append(CUT_MARK);
    }
    // What does not become a record neither opens the window nor counts.
    if (parsed.Text.trimmed().isEmpty() || !IsEnabled(parsed.Level)) {
        return;
    }
    if (!WindowTimer_.isActive()) {
        Lines_ = 0;
        Bytes_ = 0;
        WindowTimer_.start();
    }
    if (Lines_ >= MAX_LINES_PER_WINDOW) {
        ++Dropped_;
        LinesHit_ = true;
        return;
    }
    if (Bytes_ + parsed.Text.size() > MAX_BYTES_PER_WINDOW) {
        ++Dropped_;
        BytesHit_ = true;
        return;
    }
    ++Lines_;
    Bytes_ += parsed.Text.size();
    Write(parsed);
}

bool BackendStderr::IsEnabled(EStderrLevel level) const {
    switch (level) {
        case EStderrLevel::Debug:
            return Category_.isDebugEnabled();
        case EStderrLevel::Info:
            return Category_.isInfoEnabled();
        case EStderrLevel::Warning:
            return Category_.isWarningEnabled();
        case EStderrLevel::Critical:
            return Category_.isCriticalEnabled();
    }
    return false;
}

void BackendStderr::Write(const StderrLine& line) {
    const QString text = QString::fromUtf8(line.Text);
    QMessageLogger logger(nullptr, 0, nullptr, Category_.categoryName());
    switch (line.Level) {
        case EStderrLevel::Debug:
            logger.debug().noquote() << text;
            break;
        case EStderrLevel::Info:
            logger.info().noquote() << text;
            break;
        case EStderrLevel::Warning:
            logger.warning().noquote() << text;
            break;
        case EStderrLevel::Critical:
            logger.critical().noquote() << text;
            break;
    }
}

void BackendStderr::ReportDropped() {
    if (Dropped_ == 0) {
        return;
    }
    const qint64 dropped = std::exchange(Dropped_, 0);
    const QString lines = QStringLiteral("%1 lines").arg(MAX_LINES_PER_WINDOW);
    const QString bytes = QStringLiteral("%1 bytes").arg(MAX_BYTES_PER_WINDOW);
    const QString limit = LinesHit_ && BytesHit_
                              ? lines + QStringLiteral(" or ") + bytes
                          : BytesHit_ ? bytes
                                      : lines;
    LinesHit_ = false;
    BytesHit_ = false;
    if (Category_.isWarningEnabled()) {
        QMessageLogger(nullptr, 0, nullptr, Category_.categoryName())
                .warning()
                .noquote()
            << QStringLiteral(
                   "%1 lines dropped: more than %2 in %3 ms on stderr")
                   .arg(dropped)
                   .arg(limit)
                   .arg(WINDOW.count());
    }
}

}  // namespace roost
