#pragma once

#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>

#include <chrono>
#include <optional>

#include "claude/backend/claude_run.hpp"
#include "claude/backend/queued_prompts.hpp"

// The status line of Claude Code under the input of the chat (design.md §7,
// "Чат Claude", 06-panels.md): the `statusLine` setting, the command run with
// the JSON of https://code.claude.com/docs/en/statusline on its stdin, and its
// output cut into rows of styled spans for the window to draw.
namespace roost::claude {

struct StatusLineSetting {
    QString Command;
    // Characters of indent on both sides.
    int Padding = 0;
    // Seconds between runs without an event; 0: only on events.
    int RefreshSeconds = 0;
    bool operator==(const StatusLineSetting&) const = default;
};

// Where the files are: the settings of the user, the managed settings of an
// organisation (`managed-settings.json`, with `managed-settings.d/*.json` next
// to it), and the file of Claude Code that records the trusted workspaces
// (`~/.claude.json`).
struct StatusLineFiles {
    QString UserSettings;
    QString ClaudeJson;
    QString ManagedSettings;
};

// Where Claude Code looks for the managed settings on this system.
QString DefaultManagedSettingsPath();

// The root of the project of `cwd` as Claude Code takes it: the root of the
// git repository (for a linked worktree, of the main checkout), else `cwd`.
struct ProjectRoot {
    QString Path;
    bool InGit = false;
};
ProjectRoot FindProjectRoot(const QString& cwd);

// The `statusLine` that Claude Code takes for a session in `cwd`: the first of
// the managed settings, `<root>/.claude/settings.local.json` (then the one in
// `<cwd>/.claude/`, where older versions kept it), `<cwd>/.claude/
// settings.json` and the user's settings that has the key. In a workspace
// that Claude Code does not trust (IsTrusted) there is no status line at all.
// With `allowManagedHooksOnly` in the managed settings only they are read. The
// files of the managed settings (the file, then its drop-ins) merge nested
// blocks key by key, a later file replacing any other value. A key that is no
// command (`type` other than "command", or no command) means no status line.
// `disableAllHooks` (the first level that sets it) turns the status line off,
// but for one in the managed settings, unless the managed settings set it
// themselves.
std::optional<StatusLineSetting> ReadStatusLineSetting(
    const StatusLineFiles& files, const QString& cwd);

// The workspace of `cwd` is trusted, as Claude Code records the answer to its
// trust dialog in `projects` of `claudeJson` (`hasTrustDialogAccepted`): in a
// git repository the answer for its root only (a trusted parent does not
// reach a clone or a submodule), else the one for `cwd` or a parent. The file
// is read, never written.
bool IsTrusted(const QString& claudeJson, const QString& cwd);

inline constexpr int MAX_STATUS_ROWS = 16;
// The output past this is not read: the run is killed.
inline constexpr qint64 MAX_STATUS_BYTES = 32 * 1024;

// The output of the command as rows of spans: `[[{t, fg?, b?, d?, i?, u?,
// href?}]]`. `fg` is an ANSI colour 0-15 (a number) or a string `#rrggbb`;
// `href` is an http or https address. ANSI SGR colours and styles and OSC 8
// links are kept; backgrounds, every other control sequence and every control
// character are dropped. At most MAX_STATUS_ROWS rows, trailing empty ones cut.
QJsonArray ParseStatusLineOutput(QByteArrayView output);

// What roost knows of the session for the JSON on stdin.
struct StatusLineSession {
    QString SessionId;
    QString SessionName;
    QString TranscriptPath;
    QString Cwd;
    QString ModelId;
    QString Mode;
    std::optional<TokenUsage> Usage;
    // The file showed more than 200k tokens in the context at some turn: the
    // window is 1M, also after `/compact` brought the tokens down.
    bool WideWindow = false;
    qint64 Turns = 0;
    qint64 Compactions = 0;
    // The width of the chat column in characters, from the window.
    int Columns = 80;
};

// The JSON that the command reads: only what roost knows, so no cost and no
// rate limits.
QByteArray StatusLineJson(const StatusLineSession& session);

// The context window of a model id: 1M for `[1m]`, for a model that has it by
// default, or when the session was seen over 200k; else 200k.
qint64 ContextWindowTokens(const QString& modelId, bool seenOver200k);

// The status line of one chat. It runs the command when the session has a new
// assistant message, `/compact` ended, the mode or the width changed, the
// setting changed (at once, no debounce) and every `refreshInterval`; a new
// run cancels the one in flight, and one over `timeout` is killed.
class StatusLine : public QObject {
    Q_OBJECT

public:
    StatusLine(StatusLineFiles files, std::chrono::milliseconds debounce,
               std::chrono::milliseconds timeout, QObject* parent = nullptr);
    ~StatusLine() override;

    // The session as it is now; a change of what the command depends on
    // schedules a run.
    void SetSession(const StatusLineSession& session);
    // `{rows, padding}`, or an empty object when there is no setting or the
    // command printed nothing.
    QJsonObject Output() const;
    // How many times the settings were read: the watcher batches what the
    // files and the directories of the project report.
    qint64 SettingReads() const { return SettingReads_; }

signals:
    void Changed();

private:
    // Reads the setting again; true when it changed and the new one has run
    // (or there is none now).
    bool Reload();
    void SyncWatcher();
    // The files that the setting depends on, with size and time: what the
    // watcher saw is a change only if this is.
    QStringList Fingerprint() const;
    void Run();
    void Cancel();
    void Finish(const QString& command, const RunResult& result);
    void SetRows(QJsonArray rows);

    StatusLineFiles Files_;
    std::chrono::milliseconds Timeout_;
    QFileSystemWatcher Watcher_;
    QTimer DebounceTimer_;
    // Batches the events of the watcher: a build in the project root makes
    // hundreds of them.
    QTimer WatchTimer_;
    QStringList Fingerprint_;
    qint64 SettingReads_ = 0;
    QTimer RefreshTimer_;
    std::optional<StatusLineSetting> Setting_;
    StatusLineSession Session_;
    bool HaveSession_ = false;
    QPointer<ClaudeRun> Run_;
    // Counts the runs; the answer of one that was cancelled is dropped.
    quint64 Generation_ = 0;
    QJsonArray Rows_;
    // Commands whose failure is logged already: one line each.
    QSet<QString> Logged_;
};

}  // namespace roost::claude
