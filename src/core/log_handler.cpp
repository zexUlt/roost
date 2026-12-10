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
#include <vector>

namespace roost {

namespace {

// What the handler does with a record after it is counted: the sink (none for
// counting only) and whether the previous handler goes on with it. The two are
// read together, as one pointer, so a record sees the pair of one Install and
// never the sink of one and the pass-on of another.
struct Sinking {
    std::optional<LogSink> Sink;
    bool PassOn = false;
};

// Set before the handler is installed and cleared after it is removed, so a
// message in between sees one or the other. The handler itself stays installed
// when the sink is replaced (Install), so no record of the replacement goes
// uncounted or skips the previous handler. A Sinking that Install replaced is
// not deleted then (a thread may still be inside Handle with it): it is kept in
// RETIRED, and UninstallLogHandler deletes it with the current one.
std::atomic<const Sinking*> ACTIVE{nullptr};
std::mutex RETIRED_MUTEX;
std::vector<const Sinking*> RETIRED;
std::atomic<QtMessageHandler> PREVIOUS_HANDLER{nullptr};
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

// The file of a record of the QML engine (a ReferenceError and the like), as
// Qt wrote it: the engine makes the context from `url.toString().toLatin1()`,
// so a character beyond Latin-1 is a "?" in it, and the path of the file in
// UTF-8 is not recoverable from the context. The message of such a record
// begins with the same URL in full ("<url>:<line>: <error>", from
// QQmlError::toString), as many characters long as the context has bytes. That
// start is the file if it gives the context the way Qt does (toLatin1), which
// a message that is not of the engine does not do. Empty if the message does
// not begin with the file.
QString FileFromEngineMessage(QByteArrayView file, const QString& message) {
    const qsizetype length = file.size();
    if (message.size() <= length || message.at(length) != u':') {
        return {};
    }
    const QString candidate = message.left(length);
    if (candidate.toLatin1() != file) {
        return {};
    }
    return candidate;
}

// The category the file of the record is filed under, empty if none.
QByteArray CategoryOfFile(const QMessageLogContext& context,
                          const QString& message) {
    if (context.file == nullptr || !IsScriptFile(context.file)) {
        return {};
    }
    // The file of a QML record is the URL of the file.
    QString path = FileFromEngineMessage(context.file, message);
    if (path.isEmpty()) {
        path = QString::fromUtf8(context.file);
    }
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
    const QByteArray category = CategoryOfFile(original, message);
    std::optional<QMessageLogContext> filed;
    if (!category.isEmpty()) {
        filed.emplace(original.file, original.line, original.function,
                      category.constData());
    }
    const QMessageLogContext& context = filed ? *filed : original;
    // One read for the sink and the pass-on. Before the first Install and
    // after Uninstall there is none: the record goes on.
    const Sinking* const sinking = ACTIVE.load(std::memory_order_acquire);
    if (sinking != nullptr) {
        if (sinking->Sink) {
            sinking->Sink->Write(FormatLogLine(type, context, message));
        }
        if (!sinking->PassOn) {
            return;
        }
    }
    if (const QtMessageHandler previous = PREVIOUS_HANDLER.load()) {
        previous(type, context, message);
        return;
    }
    // Qt 6.12 returns its default handler from qInstallMessageHandler (checked
    // on macOS: a roostd without --log, its stderr a file, still reaches
    // os_log through it), so only a Qt that returns null gets here. Qt's own
    // handler is not public: this is what it prints to stderr, without its
    // os_log or journald.
    const QByteArray line =
        qFormatLogMessage(type, context, message).toLocal8Bit();
    std::fprintf(stderr, "%s\n", line.constData());
    std::fflush(stderr);
}

}  // namespace

namespace {

void Install(std::optional<LogSink> sink, LogPassOn passOn) {
    // The one that is replaced is kept, not deleted: see ACTIVE.
    const Sinking* const replaced = ACTIVE.exchange(
        new Sinking{.Sink = std::move(sink),
                    .PassOn = passOn == LogPassOn::ToPreviousHandler},
        std::memory_order_acq_rel);
    if (replaced != nullptr) {
        const std::lock_guard lock(RETIRED_MUTEX);
        RETIRED.push_back(replaced);
    }
    if (!INSTALLED.exchange(true)) {
        // Qt hands the previous handler over only as it swaps in ours, so for
        // the one record that another thread logs between the two calls the
        // previous handler is not known yet: it is printed by Handle itself.
        // The first call is made before the process has other threads.
        PREVIOUS_HANDLER.store(qInstallMessageHandler(&Handle));
    }
}

}  // namespace

void InstallLogHandler(LogSink sink, LogPassOn passOn) {
    Install(std::move(sink), passOn);
}

void InstallLogCounting() {
    Install(std::nullopt, LogPassOn::ToPreviousHandler);
}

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
    // The previous handler goes back first, while Handle still has what it
    // needs for a record that is already inside it.
    qInstallMessageHandler(PREVIOUS_HANDLER.load());
    PREVIOUS_HANDLER.store(nullptr);
    // No thread logs meanwhile (the contract of this function).
    delete ACTIVE.exchange(nullptr);
    const std::lock_guard lock(RETIRED_MUTEX);
    for (const Sinking* const retired : RETIRED) {
        delete retired;
    }
    RETIRED.clear();
}

}  // namespace roost
