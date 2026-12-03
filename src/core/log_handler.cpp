#include "core/log_handler.hpp"

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QStringList>
#include <QUrl>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <optional>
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

// The directories whose QML and JS files have a category of their own. On the
// heap and never deleted, as the sink: a thread that logs while the process
// ends finds it. Nothing logs under the lock.
struct FileCategory {
    // Each with a trailing slash.
    QStringList Prefixes;
    QByteArray Category;
};

struct FileCategories {
    std::mutex Mutex;
    QList<FileCategory> List;
};

FileCategories& Categories() {
    static FileCategories* const CATEGORIES = new FileCategories;
    return *CATEGORIES;
}

bool IsScriptFile(QByteArrayView file) {
    return file.endsWith(".qml") || file.endsWith(".js") ||
           file.endsWith(".mjs");
}

// The category the file of the record is filed under, empty if none.
QByteArray CategoryOfFile(const QMessageLogContext& context) {
    if (context.file == nullptr || !IsScriptFile(context.file)) {
        return {};
    }
    // The file of a QML record is the URL of the file.
    QString path = QString::fromUtf8(context.file);
    if (path.startsWith(QLatin1String("file:"))) {
        path = QUrl(path).toLocalFile();
    }
    FileCategories& categories = Categories();
    const std::lock_guard lock(categories.Mutex);
    for (const FileCategory& entry : std::as_const(categories.List)) {
        for (const QString& prefix : entry.Prefixes) {
            if (path.startsWith(prefix)) {
                return entry.Category;
            }
        }
    }
    return {};
}

void Handle(QtMsgType type, const QMessageLogContext& original,
            const QString& message) {
    COUNTER.Count(type);
    // A context cannot be copied: a new one with the category.
    const QByteArray category = CategoryOfFile(original);
    std::optional<QMessageLogContext> filed;
    if (!category.isEmpty()) {
        filed.emplace(original.file, original.line, original.function,
                      category.constData());
    }
    const QMessageLogContext& context = filed ? *filed : original;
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

QByteArray PluginLogCategory(const QString& pluginId) {
    return QByteArrayLiteral("roost.plugin.") + pluginId.toUtf8();
}

void SetLogCategoryOfFiles(const QString& directory,
                           const QByteArray& category) {
    FileCategory entry{.Prefixes = {}, .Category = category};
    for (const QString& spelling :
         {QDir::cleanPath(QFileInfo(directory).absoluteFilePath()),
          QFileInfo(directory).canonicalFilePath()}) {
        if (!spelling.isEmpty() && !entry.Prefixes.contains(spelling + u'/')) {
            entry.Prefixes.append(spelling + u'/');
        }
    }
    FileCategories& categories = Categories();
    const std::lock_guard lock(categories.Mutex);
    for (FileCategory& existing : categories.List) {
        if (existing.Category == category) {
            existing = std::move(entry);
            return;
        }
    }
    categories.List.append(std::move(entry));
}

void DropLogCategoryOfFiles(const QByteArray& category) {
    FileCategories& categories = Categories();
    const std::lock_guard lock(categories.Mutex);
    categories.List.removeIf(
        [&](const FileCategory& entry) { return entry.Category == category; });
}

void UninstallLogHandler() {
    if (!INSTALLED.exchange(false)) {
        return;
    }
    LogSink* const sink = ACTIVE_SINK.exchange(nullptr);
    qInstallMessageHandler(PREVIOUS_HANDLER.exchange(nullptr));
    delete sink;
}

}  // namespace roost
