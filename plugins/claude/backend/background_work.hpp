#pragma once

#include <QByteArrayView>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include <vector>

// What the session has running besides its own turn, as the TUI shows it in
// the footer: subagents (`Agent` or `Task` calls), background shell commands
// (`Bash` with `run_in_background`) and monitors (`Monitor`). The backend reads
// it from the transcript file itself, in the same pass as the queued prompts
// (QueuedPrompts), and gives it to the chat in the `work` of `status`
// (07-agent-adapters.md, "Фоновая работа").
//
// A call starts the entry; it ends with the result of a foreground subagent, a
// `task-notification` record for a background one (matched by `tool-use-id`,
// else by the task id that the result of the start call named) or the result
// of a `TaskStop` for its `task_id`. Every other line is skipped without a
// parse.
namespace roost::claude {

struct WorkItem {
    // The id of the call that started it: the `id` of its `tool` item.
    QString Id;
    // `agent`, `shell` or `monitor`.
    QString Kind;
    bool Background = false;
    // The description of the call, else its command.
    QString Title;
    // `subagent_type` of a subagent.
    QString Type;
    // The task id from the result of the start call.
    QString TaskId;
    qint64 StartedAt = 0;
    bool Ended = false;
    qint64 EndedAt = 0;
    // `exit 1`, `stopped`, `ended`, `expired`.
    QString Outcome;
    bool Failed = false;
    // The last tool call of a subagent, from its own transcript.
    QString Step;
    // The `session_context` of a new process that came while the subagent
    // ran, ms; 0 when none. It lives on if its own file was written since, or
    // until UNVERIFIED_GRACE_MS has passed.
    qint64 UnverifiedSince = 0;
};

// The kinds that the reader of a transcript meets and does not know: a line
// for each kind once, with the name of the kind and nothing of the file's
// content, for the log of the backend.
class UnknownKinds {
public:
    // `what` says what the kind is of ("record type"), `name` is read from
    // the file: a name that is no identifier is told as `(odd name)`.
    void Note(const QString& what, QByteArrayView name);
    QStringList Take();

    // Distinct kinds told per reader of a transcript; after them one line says
    // the rest is not.
    static constexpr qsizetype MAX_KINDS = 20;

private:
    QSet<QString> Seen_;
    QStringList Warnings_;
};

class BackgroundWork {
public:
    // How long a finished shell or monitor stays in the list, ms.
    static constexpr qint64 KEEP_FINISHED_MS = 30'000;
    // How long a subagent of an old process may stay silent after the record
    // of the new one before it is taken for dead, ms. Over 1944 subagent
    // transcripts the gap between entries is p99 130 s, p99.9 561 s.
    static constexpr qint64 UNVERIFIED_GRACE_MS = 600'000;

    void Clear();

    // One line of the transcript, without its newline.
    void Feed(QByteArrayView line);

    // The last step of each running subagent, from
    // `<transcript without .jsonl>/subagents/` next to the transcript.
    // `nowMs` is the clock for the grace period of an unverified subagent.
    void RefreshSteps(const QString& transcriptPath,
                      qint64 nowMs = QDateTime::currentMSecsSinceEpoch());

    bool HasRunningAgent() const;

    // The running entries and those that ended less than KEEP_FINISHED_MS
    // before `nowMs`, in the order they started.
    QJsonArray ToJson(qint64 nowMs) const;

    const std::vector<WorkItem>& Items() const { return Items_; }

    // The statuses of notifications that are not known, once each.
    QStringList TakeWarnings() { return Unknown_.Take(); }

private:
    WorkItem* Find(const QString& toolUseId, const QString& taskId);
    void Start(const QJsonObject& block, qint64 at);
    void Finish(const QJsonObject& record);
    void Notify(const QString& text, qint64 at);
    void Remove(const QString& toolUseId);
    // Drops what ended more than KEEP_FINISHED_MS before `at`.
    void Prune(qint64 at);
    void End(WorkItem& item, qint64 at, const QString& outcome, bool failed);
    bool WaitsForResult(QByteArrayView line) const;

    std::vector<WorkItem> Items_;
    // Kept by Clear: a status is told once per chat, not once per rescan.
    UnknownKinds Unknown_;
    // `TaskStop` calls that have no result yet: call id to `task_id`.
    QHash<QString, QString> Stops_;
    // Subagent transcripts: call id to the file, and the metas read so far.
    QHash<QString, QString> StepFiles_;
    QSet<QString> ReadMetas_;
    // Subagents with no meta at the last look, and the directory's mtime then.
    QSet<QString> MissedAgents_;
    QDateTime DirectoryStamp_;
    // A `compact_boundary` was seen and its `session_context` is to come.
    bool CompactPending_ = false;
};

// The transcript of the subagent that the call `toolUseId` of the session
// started, by the metas next to it; empty when there is none (yet).
QString FindSubagentTranscript(const QString& sessionTranscript,
                               const QString& toolUseId);

// The meta of the subagent says `finished`, and its transcript was not written
// since (a subagent that was resumed).
bool SubagentFinished(const QString& subagentTranscript);

}  // namespace roost::claude
