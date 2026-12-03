#include "core/log_handler.hpp"

#include <QByteArray>

#include <atomic>
#include <cstdio>
#include <utility>

namespace roost {

namespace {

// What the handler uses. Set before the handler is installed and cleared
// after it is removed, so a message in between sees one or the other.
std::atomic<LogSink*> ACTIVE_SINK{nullptr};
std::atomic<QtMessageHandler> PREVIOUS_HANDLER{nullptr};
std::atomic<bool> PASS_ON{false};
std::atomic<bool> INSTALLED{false};
LogCounter COUNTER;

void Handle(QtMsgType type, const QMessageLogContext& context,
            const QString& message) {
    COUNTER.Count(type);
    if (const LogSink* const sink =
            ACTIVE_SINK.load(std::memory_order_acquire)) {
        sink->Write(FormatLogLine(type, context, message));
    }
    if (!PASS_ON.load(std::memory_order_relaxed)) {
        return;
    }
    if (const QtMessageHandler previous = PREVIOUS_HANDLER.load()) {
        previous(type, context, message);
        return;
    }
    // Qt's own handler is not public: this is what it prints to stderr.
    const QByteArray line =
        qFormatLogMessage(type, context, message).toLocal8Bit();
    std::fprintf(stderr, "%s\n", line.constData());
    std::fflush(stderr);
}

}  // namespace

namespace {

void Install(LogSink* sink, LogPassOn passOn) {
    UninstallLogHandler();
    PASS_ON.store(passOn == LogPassOn::ToPreviousHandler);
    ACTIVE_SINK.store(sink, std::memory_order_release);
    INSTALLED.store(true);
    PREVIOUS_HANDLER.store(qInstallMessageHandler(&Handle));
}

}  // namespace

void InstallLogHandler(LogSink sink, LogPassOn passOn) {
    Install(new LogSink(std::move(sink)), passOn);
}

void InstallLogCounting() { Install(nullptr, LogPassOn::ToPreviousHandler); }

const LogCounter& InstalledLogCounts() { return COUNTER; }

void UninstallLogHandler() {
    if (!INSTALLED.exchange(false)) {
        return;
    }
    LogSink* const sink = ACTIVE_SINK.exchange(nullptr);
    qInstallMessageHandler(PREVIOUS_HANDLER.exchange(nullptr));
    delete sink;
}

}  // namespace roost
