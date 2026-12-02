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

void InstallLogHandler(LogSink sink, LogPassOn passOn) {
    UninstallLogHandler();
    PASS_ON.store(passOn == LogPassOn::ToPreviousHandler);
    ACTIVE_SINK.store(new LogSink(std::move(sink)), std::memory_order_release);
    PREVIOUS_HANDLER.store(qInstallMessageHandler(&Handle));
}

const LogCounter& InstalledLogCounts() { return COUNTER; }

void UninstallLogHandler() {
    LogSink* const sink = ACTIVE_SINK.exchange(nullptr);
    if (sink == nullptr) {
        return;
    }
    qInstallMessageHandler(PREVIOUS_HANDLER.exchange(nullptr));
    delete sink;
}

}  // namespace roost
