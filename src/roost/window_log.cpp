#include "roost/window_log.hpp"

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSysInfo>

#include <utility>

#include "core/log_handler.hpp"
#include "core/log_sink.hpp"
#include "core/protocol.hpp"
#include "core/version.hpp"

namespace roost {

namespace {

Q_LOGGING_CATEGORY(WindowCategory, "roost.window", QtInfoMsg)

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
    return protocol::LogDirectory(socketPath) + u'/' +
           protocol::WINDOW_LOG_FILE;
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
        // No file, but the records are still counted (Roost.logs) and filed
        // under the category of a plugin's QML files; this warning too.
        InstallLogCounting();
        qWarning("roost: no window log: %s; records are not written to a file",
                 qPrintable(opened.error()));
        return false;
    }
    InstallLogHandler(std::move(*opened), LogPassOn::ToPreviousHandler);
    return true;
}

const LogCounter& WindowLogCounts() { return InstalledLogCounts(); }

void UninstallWindowLog() { UninstallLogHandler(); }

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
