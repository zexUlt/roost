#pragma once

#include <QByteArrayView>
#include <QHash>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <vector>

#include "claude/backend/background_work.hpp"
#include "claude/backend/chat_items.hpp"
#include "claude/backend/slash_commands.hpp"

// The prompts that the person sent during a turn (design.md §7, "Chat
// Claude"): Claude Code writes them to the transcript as `queued_command`
// attachments, and `_session/read` of the adapter gives nothing for them. The
// backend reads these attachments from the file itself; every other line is
// skipped without a parse. The same scan keeps the model of the last assistant
// message, the last `permission-mode` record and the background work
// (subagents, shells, monitors), which the status of the chat shows in its
// footer.
namespace roost::claude {

// The `usage` of the last assistant message, as the status line of Claude Code
// takes its context window from it.
struct TokenUsage {
    qint64 Input = 0;
    qint64 Output = 0;
    qint64 CacheCreation = 0;
    qint64 CacheRead = 0;
    bool operator==(const TokenUsage&) const = default;
};

// The output of `/model` or `/effort`: the record whose parent is the record of
// the command. `Count` grows with each one.
struct CommandReply {
    qint64 Count = 0;
    // The output is not the one of a change.
    bool Failed = false;
    // The display name of the model or the effort level; failed: the output.
    QString Value;
};

// A row of the table of `/context`, both cells as Claude Code wrote them.
struct ContextCategory {
    QString Name;
    QString Tokens;
};

// The Markdown that `/context` writes for the model, typed in the terminal or
// sent by the chat. `Count` grows with each one.
struct ContextReply {
    qint64 Count = 0;
    // The last one has no table that is known.
    bool Failed = false;
    // What the context is made of, by the last one that was read; none after a
    // `compact_boundary`. `At`: the time of its record, epoch seconds, or 0.
    std::vector<ContextCategory> Rows;
    qint64 At = 0;
};

class QueuedPrompts {
public:
    // Reads what was added to the file since the last call, up to its last
    // newline, and gives all the prompts found so far. A file that is another
    // one (inode) or shorter is read from the start; one that is not there
    // gives none.
    const std::vector<QueuedPrompt>& Scan(const QString& path);

    // One line of the transcript, without its newline. Public for the tests.
    void Feed(QByteArrayView line);

    const std::vector<QueuedPrompt>& Prompts() const { return Prompts_; }

    // The prompts of the person that wait in the queue of Claude Code (it is
    // busy), oldest first: they come from `queue-operation` records and leave
    // when Claude Code takes them. At most MAX_WAITING, the text cut.
    const QStringList& Waiting() const { return Waiting_; }

    // How many records the scan met that a message of the person that was just
    // sent leaves: queued with its text, typed, or a slash command. A send
    // looks here for what it sent. Taking from the queue is not one: what is
    // taken may be an earlier message.
    qint64 Received() const { return Received_; }

    // The record types, attachment types and notification statuses that the
    // scan met and does not know, one line for each, once per chat: the name
    // of the kind and nothing of the file's content.
    QStringList TakeWarnings();

    // The `model` of the last assistant message and the `permissionMode` of
    // the last `permission-mode` record; empty while the file has none.
    const QString& Model() const { return Model_; }
    const QString& Mode() const { return Mode_; }

    // The top-level `effort` of the last assistant message; empty when that
    // record has none.
    const QString& Effort() const { return Effort_; }
    const CommandReply& ModelReply() const { return ModelReply_; }
    const CommandReply& EffortReply() const { return EffortReply_; }
    const ContextReply& Categories() const { return Categories_; }
    // The display name of the model that `/model` set, until a message of the
    // assistant; the record has no id of the model.
    const QString& SwitchedModel() const { return SwitchedModel_; }
    // The usage of the last assistant message that has one; none yet: nullopt.
    const std::optional<TokenUsage>& Usage() const { return Usage_; }
    // A `compact_boundary` came after the answer that Usage() is of.
    bool Compacted() const { return Compacted_; }
    // Some assistant message had more than 200k tokens in its context, so the
    // window of the session is wider than 200k.
    bool WideWindow() const { return WideWindow_; }
    // How many assistant records and `compact_boundary` records the file has:
    // the status line runs again when either grows.
    qint64 Turns() const { return Turns_; }
    qint64 Compactions() const { return Compactions_; }

    // The skills of the last `skill_listing` attachments (user, plugin and
    // bundled ones), for the commands of the chat; none until the first turn.
    const std::vector<SlashCommand>& Skills() const { return Skills_; }

    // The subagents, background shells and monitors that the file shows
    // running (BackgroundWork), from the same scan.
    BackgroundWork& Work() { return Work_; }
    const BackgroundWork& Work() const { return Work_; }

private:
    void Reset();
    void NoteKinds(QByteArrayView line);
    void FeedQueueOperation(QByteArrayView line);
    void FeedSkillListing(QByteArrayView line);
    void FeedCommandReply(QByteArrayView line);
    void FeedContextUsage(QByteArrayView line);
    void FeedUserSource(QByteArrayView line);
    // Takes the waiting prompt with this text, else the oldest.
    void DropWaiting(const QString& text, bool anyIfNone);

    std::vector<QueuedPrompt> Prompts_;
    QStringList Waiting_;
    // `commandUuid` -> text of a prompt that a `remove` took in mid-turn: it
    // leaves Waiting_ with its `queued_command` attachment, not before, so
    // that the chat shows it in one place or the other.
    QHash<QString, QString> Absorbed_;
    QString Model_;
    QString Mode_;
    QString Effort_;
    CommandReply ModelReply_;
    CommandReply EffortReply_;
    ContextReply Categories_;
    // The record of the last `/model` or `/effort` that has no output yet.
    QString CommandUuid_;
    bool CommandIsEffort_ = false;
    QString SwitchedModel_;
    std::optional<TokenUsage> Usage_;
    bool WideWindow_ = false;
    bool Compacted_ = false;
    qint64 Turns_ = 0;
    qint64 Received_ = 0;
    qint64 Compactions_ = 0;
    BackgroundWork Work_;
    std::vector<SlashCommand> Skills_;
    // Kept by Reset, like the one of Work_.
    UnknownKinds Unknown_;
    // The last prompt still takes the keys of the records after it.
    bool Collecting_ = false;
    unsigned long long Inode_ = 0;
    // Where the next Scan starts: after the last newline it has seen.
    std::int64_t Offset_ = 0;
};

}  // namespace roost::claude
