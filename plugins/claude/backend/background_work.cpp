#include "claude/backend/background_work.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace roost::claude {

namespace {

constexpr std::size_t MAX_ENTRIES = 50;
// The tail of a subagent's transcript that is read for its last step.
constexpr qint64 TAIL_BYTES = 64 * 1024;
constexpr qsizetype MAX_STEP_CHARS = 80;

QString Key(const char* name) { return QString::fromLatin1(name); }

qint64 TimeOf(const QJsonObject& record) {
    return QDateTime::fromString(record.value(Key("timestamp")).toString(),
                                 Qt::ISODateWithMs)
        .toMSecsSinceEpoch();
}

// The text of `<tag>…</tag>` in a task notification; empty when it has none.
QString TagOf(const QString& text, const QString& tag) {
    const QString open = QStringLiteral("<%1>").arg(tag);
    const qsizetype from = text.indexOf(open);
    if (from < 0) {
        return {};
    }
    const qsizetype to = text.indexOf(QStringLiteral("</%1>").arg(tag), from);
    return to < 0 ? QString()
                  : text.sliced(from + open.size(), to - from - open.size());
}

// The text of a record that carries a notification: a `user` record with a
// string, or a `queued_command` attachment with its prompt. Anything that does
// not start as a notification gives an empty string.
QString NotificationOf(const QJsonObject& record) {
    const QString type = record.value(Key("type")).toString();
    QString text;
    if (type == QStringLiteral("attachment")) {
        text = record.value(Key("attachment"))
                   .toObject()
                   .value(Key("prompt"))
                   .toString();
    } else if (type == QStringLiteral("user")) {
        text = record.value(Key("message"))
                   .toObject()
                   .value(Key("content"))
                   .toString();
    }
    return text.startsWith(QStringLiteral("<task-notification")) ? text
                                                                 : QString();
}

// The result of a call that left its work running: the input flag is only a
// hint, Claude Code also moves a call to the background itself.
bool AsyncResult(const QJsonObject& named) {
    return named.value(Key("isAsync")).toBool() ||
           named.value(Key("status")).toString() ==
               QStringLiteral("async_launched") ||
           !named.value(Key("backgroundTaskId")).toString().isEmpty();
}

// A line of a tool input that tells what the call does.
QString Gist(const QJsonObject& input) {
    for (const char* name : {"description", "command", "file_path", "pattern",
                             "query", "url", "path", "prompt"}) {
        const QString value = input.value(Key(name)).toString().simplified();
        if (!value.isEmpty()) {
            return value;
        }
    }
    return {};
}

QString Elide(const QString& text) {
    return text.size() <= MAX_STEP_CHARS
               ? text
               : text.first(MAX_STEP_CHARS - 1) + QChar(0x2026);
}

// The last tool call in the tail of a subagent's transcript, `Read /a/b.cpp`.
QString LastStep(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const qint64 from = std::max<qint64>(0, file.size() - TAIL_BYTES);
    if (!file.seek(from)) {
        return {};
    }
    const QList<QByteArray> lines = file.readAll().split('\n');
    // The first line of a tail that starts inside the file is cut.
    for (qsizetype at = lines.size() - 1; at >= (from > 0 ? 1 : 0); --at) {
        if (!lines[at].contains("\"type\":\"tool_use\"")) {
            continue;
        }
        const QJsonArray content = QJsonDocument::fromJson(lines[at])
                                       .object()
                                       .value(Key("message"))
                                       .toObject()
                                       .value(Key("content"))
                                       .toArray();
        for (qsizetype i = content.size() - 1; i >= 0; --i) {
            const QJsonObject block = content[i].toObject();
            if (block.value(Key("type")).toString() ==
                QStringLiteral("tool_use")) {
                const QString gist = Gist(block.value(Key("input")).toObject());
                return Elide(block.value(Key("name")).toString() +
                             (gist.isEmpty() ? QString() : " " + gist));
            }
        }
    }
    return {};
}

}  // namespace

void UnknownKinds::Note(const QString& what, QByteArrayView name) {
    static const QRegularExpression IDENTIFIER(
        QStringLiteral("^[A-Za-z0-9_.-]{1,40}$"));
    const QString text = QString::fromUtf8(name);
    const QString shown =
        IDENTIFIER.match(text).hasMatch() ? text : QStringLiteral("(odd name)");
    if (Seen_.contains(what + QLatin1Char('/') + shown)) {
        return;
    }
    // A bound for a file that makes up names: the last line says it, once.
    if (Seen_.size() > MAX_KINDS) {
        return;
    }
    if (Seen_.size() == MAX_KINDS) {
        Seen_.insert(QString());
        Warnings_.append(
            QStringLiteral("transcript: further unknown kinds are not logged"));
        return;
    }
    Seen_.insert(what + QLatin1Char('/') + shown);
    Warnings_.append(
        QStringLiteral("transcript %1 \"%2\" is not known; ignored")
            .arg(what, shown));
}

QStringList UnknownKinds::Take() { return std::exchange(Warnings_, {}); }

void BackgroundWork::Clear() {
    CompactPending_ = false;
    Items_.clear();
    Stops_.clear();
    StepFiles_.clear();
    ReadMetas_.clear();
    MissedAgents_.clear();
    DirectoryStamp_ = {};
}

WorkItem* BackgroundWork::Find(const QString& toolUseId,
                               const QString& taskId) {
    for (WorkItem& item : Items_) {
        if ((!toolUseId.isEmpty() && item.Id == toolUseId) ||
            (!taskId.isEmpty() && item.TaskId == taskId)) {
            return &item;
        }
    }
    return nullptr;
}

void BackgroundWork::Remove(const QString& toolUseId) {
    std::erase_if(Items_,
                  [&](const WorkItem& item) { return item.Id == toolUseId; });
}

void BackgroundWork::End(WorkItem& item, qint64 at, const QString& outcome,
                         bool failed) {
    if (item.Ended) {
        return;
    }
    if (item.Kind == QStringLiteral("agent")) {
        // A subagent that is done is in the feed; it leaves the list.
        Remove(item.Id);
        return;
    }
    item.Ended = true;
    item.EndedAt = at;
    item.Outcome = outcome;
    item.Failed = failed;
}

bool BackgroundWork::WaitsForResult(QByteArrayView line) const {
    // The result of a foreground subagent, of a start call that has not named
    // its task yet, of a `TaskStop`.
    const auto in = [&](const QString& id) {
        return line.contains(QByteArrayView(id.toUtf8()));
    };
    return std::ranges::any_of(
               Items_,
               [&](const WorkItem& item) {
                   return !item.Ended &&
                          (item.TaskId.isEmpty() || !item.Background) &&
                          in(item.Id);
               }) ||
           std::ranges::any_of(Stops_.keys(), in);
}

void BackgroundWork::Feed(QByteArrayView line) {
    // The request blobs repeat calls that were sent already, after their
    // results.
    if (line.startsWith("{\"type\":\"api-request-blob\"")) {
        return;
    }
    // A new Claude Code process writes a `session_context` with its first
    // prompt (0-36 s after its start, none for a launch without a prompt); one
    // after a compaction follows its `compact_boundary`. A process that ended
    // took its shells and monitors with it and sends no notification. A
    // subagent may outlive it: it stays until its own file is seen not to have
    // been written since, or until the grace period passes (RefreshSteps).
    if (line.contains("\"subtype\":\"compact_boundary\"")) {
        CompactPending_ = true;
        return;
    }
    if (line.contains("\"type\":\"session_context\"")) {
        if (!CompactPending_) {
            const qint64 at = std::max<qint64>(
                1,
                TimeOf(QJsonDocument::fromJson(line.toByteArray()).object()));
            std::erase_if(Items_, [](const WorkItem& item) {
                return item.Kind != QStringLiteral("agent");
            });
            for (WorkItem& item : Items_) {
                item.UnverifiedSince = at;
            }
            Stops_.clear();
        }
        CompactPending_ = false;
        return;
    }
    const bool notification = line.contains("<task-notification>");
    // A `Bash` call without the flag is kept until its result: Claude Code
    // moves it to the background by itself or on Ctrl+B.
    const bool start = line.contains("\"type\":\"tool_use\"") &&
                       (line.contains("\"name\":\"Agent\"") ||
                        line.contains("\"name\":\"Task\"") ||
                        line.contains("\"name\":\"Monitor\"") ||
                        line.contains("\"name\":\"TaskStop\"") ||
                        line.contains("\"name\":\"Bash\""));
    const bool result = !start && !notification &&
                        line.contains("\"tool_result\"") &&
                        WaitsForResult(line);
    if (!start && !notification && !result) {
        return;
    }
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    // A subagent's own calls are in its file, not in the session.
    if (record.value(Key("isSidechain")).toBool()) {
        return;
    }
    const qint64 at = TimeOf(record);
    if (notification) {
        if (const QString text = NotificationOf(record); !text.isEmpty()) {
            Notify(text, at);
        }
        return;
    }
    if (start) {
        if (record.value(Key("type")).toString() !=
            QStringLiteral("assistant")) {
            return;
        }
        for (const QJsonValue block : record.value(Key("message"))
                                          .toObject()
                                          .value(Key("content"))
                                          .toArray()) {
            Start(block.toObject(), at);
        }
        return;
    }
    Finish(record);
}

void BackgroundWork::Start(const QJsonObject& block, qint64 at) {
    if (block.value(Key("type")).toString() != QStringLiteral("tool_use")) {
        return;
    }
    const QString name = block.value(Key("name")).toString();
    const QString id = block.value(Key("id")).toString();
    const QJsonObject input = block.value(Key("input")).toObject();
    if (name == QStringLiteral("TaskStop")) {
        Stops_.insert(id, input.value(Key("task_id")).toString());
        return;
    }
    const bool background = input.value(Key("run_in_background")).toBool();
    WorkItem item{.Id = id, .StartedAt = at};
    if (name == QStringLiteral("Agent") || name == QStringLiteral("Task")) {
        item.Kind = Key("agent");
        item.Background = background;
        item.Type = input.value(Key("subagent_type")).toString();
    } else if (name == QStringLiteral("Monitor")) {
        item.Kind = Key("monitor");
        item.Background = true;
    } else if (name == QStringLiteral("Bash")) {
        // Not shown until its result says that it runs in the background.
        item.Kind = Key("shell");
        item.Background = background;
    } else {
        return;
    }
    item.Title = input.value(Key("description")).toString().simplified();
    if (item.Title.isEmpty()) {
        item.Title = Gist(input);
    }
    Prune(at);
    Items_.push_back(std::move(item));
}

void BackgroundWork::Prune(qint64 at) {
    std::erase_if(Items_, [&](const WorkItem& item) {
        return item.Ended && at - item.EndedAt > KEEP_FINISHED_MS;
    });
}

// The result record of a call: the end of a foreground subagent or of a
// `TaskStop`, or the answer of a start call that names the task.
void BackgroundWork::Finish(const QJsonObject& record) {
    const qint64 at = TimeOf(record);
    const QJsonObject named = record.value(Key("toolUseResult")).toObject();
    for (const QJsonValue entry : record.value(Key("message"))
                                      .toObject()
                                      .value(Key("content"))
                                      .toArray()) {
        const QJsonObject block = entry.toObject();
        if (block.value(Key("type")).toString() !=
            QStringLiteral("tool_result")) {
            continue;
        }
        const QString id = block.value(Key("tool_use_id")).toString();
        const bool failed = block.value(Key("is_error")).toBool();
        if (const auto stop = Stops_.constFind(id); stop != Stops_.constEnd()) {
            const QString target = stop.value();
            Stops_.erase(stop);
            if (WorkItem* item = Find({}, target); item != nullptr && !failed) {
                End(*item, at, Key("stopped"), false);
            }
            continue;
        }
        WorkItem* item = Find(id, {});
        if (item == nullptr || item->Ended) {
            continue;
        }
        if (failed) {
            // The call did not start anything.
            Remove(id);
        } else if (!item->Background && !AsyncResult(named)) {
            if (item->Kind == QStringLiteral("shell")) {
                // A command that ran in the foreground.
                Remove(id);
            } else {
                End(*item, at, {}, false);
            }
        } else {
            item->Background = true;
            for (const char* field :
                 {"agentId", "backgroundTaskId", "taskId"}) {
                if (const QString task = named.value(Key(field)).toString();
                    !task.isEmpty()) {
                    item->TaskId = task;
                    break;
                }
            }
        }
    }
}

void BackgroundWork::Notify(const QString& text, qint64 at) {
    const QString status = TagOf(text, Key("status"));
    // The statuses that the code below tells apart; any other is read as a
    // stop. Told even for a notification of no known task.
    if (const QString known = QStringLiteral("completed failed stopped killed");
        !status.isEmpty() && !known.split(QLatin1Char(' ')).contains(status)) {
        Unknown_.Note(QStringLiteral("task-notification status"),
                      status.toUtf8());
    }
    WorkItem* item =
        Find(TagOf(text, Key("tool-use-id")), TagOf(text, Key("task-id")));
    if (item == nullptr || item->Ended) {
        return;
    }
    const QString summary = TagOf(text, Key("summary"));
    // No `status`: an event of a monitor, or a subagent that was resumed. A
    // subagent that finished its turn but waits for its own background work
    // is still running. The notice of a monitor's expiry has no status.
    const bool expired = TagOf(text, Key("event"))
                             .startsWith(QStringLiteral("[Monitor expired"));
    if (status.isEmpty() && !expired) {
        return;
    }
    // A subagent that called SubagentHandback is done: its report is in the
    // session, the notice only says that it had background work left.
    // shortcut: the English words Claude Code writes now; a record field for
    // the handback, if one appears, is the better sign.
    if (item->Kind == QStringLiteral("agent") &&
        summary.contains(QStringLiteral("is waiting on its own background")) &&
        !TagOf(text, Key("result"))
             .contains(QStringLiteral("(its SubagentHandback call)"))) {
        return;
    }
    static const QRegularExpression EXIT_CODE(
        QStringLiteral("exit code (\\d+)"));
    QString outcome;
    if (const auto code = EXIT_CODE.match(summary); code.hasMatch()) {
        outcome = QStringLiteral("exit ") + code.captured(1);
    } else if (expired) {
        outcome = Key("expired");
    } else if (status == QStringLiteral("completed")) {
        outcome = Key("ended");
    } else if (status == QStringLiteral("failed")) {
        outcome = Key("failed");
    } else {
        outcome = Key("stopped");
    }
    End(*item, at, outcome,
        status == QStringLiteral("failed") ||
            (outcome.startsWith(QStringLiteral("exit ")) &&
             outcome != QStringLiteral("exit 0")));
}

bool BackgroundWork::HasRunningAgent() const {
    return std::ranges::any_of(Items_, [](const WorkItem& item) {
        return item.Kind == QStringLiteral("agent") && !item.Ended;
    });
}

void BackgroundWork::RefreshSteps(const QString& transcriptPath, qint64 nowMs) {
    if (!HasRunningAgent()) {
        return;
    }
    QString directory = transcriptPath;
    if (directory.endsWith(QStringLiteral(".jsonl"))) {
        directory.chop(6);
    }
    directory += QStringLiteral("/subagents");
    const auto running = [](const WorkItem& item) {
        return item.Kind == QStringLiteral("agent") && !item.Ended;
    };
    // A subagent with no meta is looked for again only when the directory
    // changes, not at every refresh.
    const QDateTime stamp = QFileInfo(directory).lastModified();
    if (stamp != DirectoryStamp_) {
        DirectoryStamp_ = stamp;
        MissedAgents_.clear();
    }
    // One look at the directory serves every subagent that has no file yet.
    if (std::ranges::any_of(Items_, [&](const WorkItem& item) {
            return running(item) && !StepFiles_.contains(item.Id) &&
                   !MissedAgents_.contains(item.Id);
        })) {
        // The meta of a subagent names the call that started it. Each meta is
        // read once.
        // shortcut: a meta that Claude Code writes after the first scan of its
        // call is found by the next scan; a subagent has none for a moment
        // after its start.
        const QDir dir(directory);
        for (const QString& meta : dir.entryList(
                 {QStringLiteral("agent-*.meta.json")}, QDir::Files)) {
            if (ReadMetas_.contains(meta)) {
                continue;
            }
            QFile file(dir.filePath(meta));
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            ReadMetas_.insert(meta);
            const QString call = QJsonDocument::fromJson(file.readAll())
                                     .object()
                                     .value(Key("toolUseId"))
                                     .toString();
            if (!call.isEmpty()) {
                StepFiles_.insert(call,
                                  dir.filePath(meta.chopped(10) + ".jsonl"));
            }
        }
        for (const WorkItem& item : Items_) {
            if (running(item) && !StepFiles_.contains(item.Id)) {
                MissedAgents_.insert(item.Id);
            }
        }
    }
    for (WorkItem& item : Items_) {
        if (!running(item)) {
            continue;
        }
        const auto file = StepFiles_.constFind(item.Id);
        // Not written since the new process began: it may be silent inside a
        // long call, so it stays for UNVERIFIED_GRACE_MS, then its work is
        // taken for dead with the old process.
        if (item.UnverifiedSince > 0) {
            if (file != StepFiles_.constEnd() &&
                QFileInfo(file.value()).lastModified().toMSecsSinceEpoch() >=
                    item.UnverifiedSince) {
                item.UnverifiedSince = 0;
            } else if (nowMs - item.UnverifiedSince > UNVERIFIED_GRACE_MS) {
                item.Ended = true;
                item.Outcome = QStringLiteral("gone");
                continue;
            }
        }
        if (file != StepFiles_.constEnd()) {
            item.Step = LastStep(file.value());
        }
    }
    std::erase_if(Items_, [](const WorkItem& item) {
        return item.Ended && item.Outcome == QStringLiteral("gone");
    });
}

QJsonArray BackgroundWork::ToJson(qint64 nowMs) const {
    // A shell that has not said that it runs in the background is a command
    // of the turn. The newest MAX_ENTRIES: an old one that never ended must
    // not push out live work.
    std::vector<const WorkItem*> shown;
    for (const WorkItem& item : Items_) {
        if ((item.Ended && nowMs - item.EndedAt > KEEP_FINISHED_MS) ||
            (item.Kind == QStringLiteral("shell") && !item.Background)) {
            continue;
        }
        shown.push_back(&item);
    }
    if (shown.size() > MAX_ENTRIES) {
        shown.erase(shown.begin(),
                    shown.end() - static_cast<std::ptrdiff_t>(MAX_ENTRIES));
    }
    QJsonArray out;
    for (const WorkItem* shownItem : shown) {
        const WorkItem& item = *shownItem;
        QJsonObject entry{{Key("id"), item.Id},
                          {Key("kind"), item.Kind},
                          {Key("background"), item.Background},
                          {Key("title"), item.Title},
                          {Key("startedAt"), item.StartedAt}};
        if (!item.Type.isEmpty()) {
            entry.insert(Key("type"), item.Type);
        }
        if (!item.Step.isEmpty()) {
            entry.insert(Key("step"), item.Step);
        }
        if (item.Ended) {
            entry.insert(Key("endedAt"), item.EndedAt);
            entry.insert(Key("outcome"), item.Outcome);
            entry.insert(Key("failed"), item.Failed);
        }
        out.append(entry);
    }
    return out;
}

namespace {

constexpr QLatin1StringView META_SUFFIX{".meta.json"};
constexpr QLatin1StringView TRANSCRIPT_SUFFIX{".jsonl"};

QJsonObject ReadMeta(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)
               ? QJsonDocument::fromJson(file.readAll()).object()
               : QJsonObject();
}

}  // namespace

QString FindSubagentTranscript(const QString& sessionTranscript,
                               const QString& toolUseId) {
    if (!sessionTranscript.endsWith(TRANSCRIPT_SUFFIX)) {
        return {};
    }
    const QDir directory(sessionTranscript.chopped(TRANSCRIPT_SUFFIX.size()) +
                         QStringLiteral("/subagents"));
    for (const QString& meta : directory.entryList(
             {QStringLiteral("agent-*.meta.json")}, QDir::Files)) {
        const QString path = directory.filePath(meta);
        if (ReadMeta(path).value(Key("toolUseId")).toString() == toolUseId) {
            const QString transcript =
                path.chopped(META_SUFFIX.size()) + TRANSCRIPT_SUFFIX;
            return QFile::exists(transcript) ? transcript : QString();
        }
    }
    return {};
}

bool SubagentFinished(const QString& subagentTranscript) {
    const QString meta =
        subagentTranscript.chopped(TRANSCRIPT_SUFFIX.size()) + META_SUFFIX;
    // A second for the order of the two last writes.
    return ReadMeta(meta).value(Key("finished")).toBool() &&
           QFileInfo(subagentTranscript).lastModified() <=
               QFileInfo(meta).lastModified().addSecs(1);
}

}  // namespace roost::claude
