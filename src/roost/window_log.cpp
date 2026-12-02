#include "roost/window_log.hpp"

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSysInfo>

#include <atomic>
#include <cstdio>
#include <utility>

#include "core/log_sink.hpp"
#include "core/protocol.hpp"
#include "core/version.hpp"

namespace roost {

namespace {

Q_LOGGING_CATEGORY(WindowCategory, "roost.window", QtInfoMsg)

// What the handler uses. Set before the handler is installed and cleared
// after it is removed, so a message in between sees one or the other.
std::atomic<LogSink*> ACTIVE_FILE{nullptr};
std::atomic<QtMessageHandler> PREVIOUS_HANDLER{nullptr};
LogCounter COUNTER;

void Handle(QtMsgType type, const QMessageLogContext& context,
            const QString& message) {
    COUNTER.Count(type);
    if (const LogSink* const file =
            ACTIVE_FILE.load(std::memory_order_acquire)) {
        file->Write(FormatLogLine(type, context, message));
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

const char* GraphicsApiName(QSGRendererInterface::GraphicsApi api) {
    switch (api) {
        case QSGRendererInterface::Unknown:
            return "unknown";
        case QSGRendererInterface::Software:
            return "software";
        case QSGRendererInterface::OpenGL:
            return "opengl";
        case QSGRendererInterface::Direct3D11:
            return "direct3d11";
        case QSGRendererInterface::Vulkan:
            return "vulkan";
        case QSGRendererInterface::Metal:
            return "metal";
        case QSGRendererInterface::Null:
            return "null";
        case QSGRendererInterface::Direct3D12:
            return "direct3d12";
        default:
            return "other";
    }
}

}  // namespace

QString WindowLogPath(const QString& socketPath) {
    return protocol::LogDirectory(socketPath) + QStringLiteral("/roost.log");
}

bool InstallWindowLog(const QString& path, qint64 rotateAbove) {
    if (!LogMessagePatternIsInstalled()) {
        // Not qWarning: the handler is not installed yet, and the line would
        // be in the pattern that did not take.
        std::fputs(
            "roost: QT_MESSAGE_PATTERN was read before roost set its "
            "pattern; roost.log lines follow it\n",
            stderr);
    }
    auto opened = LogSink::Open(path, rotateAbove);
    if (!opened) {
        qWarning("roost: no window log: %s", qPrintable(opened.error()));
        return false;
    }
    UninstallWindowLog();
    ACTIVE_FILE.store(new LogSink(std::move(*opened)),
                      std::memory_order_release);
    PREVIOUS_HANDLER.store(qInstallMessageHandler(&Handle));
    return true;
}

const LogCounter& WindowLogCounts() { return COUNTER; }

void UninstallWindowLog() {
    LogSink* const file = ACTIVE_FILE.exchange(nullptr);
    if (file == nullptr) {
        return;
    }
    qInstallMessageHandler(PREVIOUS_HANDLER.exchange(nullptr));
    delete file;
}

void LogWindowStartup() {
    qCInfo(WindowCategory, "roost %s, Qt %s, %s, %s, platform %s",
           VersionString().c_str(), qVersion(),
           qPrintable(QSysInfo::prettyProductName()),
           qPrintable(QSysInfo::currentCpuArchitecture()),
           qPrintable(QGuiApplication::platformName()));
}

void LogGraphicsApiWhenReady(QQuickWindow* window) {
    if (window == nullptr) {
        return;
    }
    // From the render thread; queued to ours, where the interface is read.
    QObject::connect(
        window, &QQuickWindow::sceneGraphInitialized, window,
        [window] {
            if (const QSGRendererInterface* const renderer =
                    window->rendererInterface()) {
                qCInfo(WindowCategory, "graphics API %s",
                       GraphicsApiName(renderer->graphicsApi()));
            }
        },
        Qt::SingleShotConnection);
}

}  // namespace roost
