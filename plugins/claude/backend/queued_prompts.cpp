#include "claude/backend/queued_prompts.hpp"

#include <sys/stat.h>

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/chat_items.hpp"

namespace roost::claude {

namespace {

constexpr qint64 CHUNK_BYTES = 1024 * 1024;
constexpr qsizetype MAX_WAITING = 20;
constexpr qsizetype MAX_WAITING_TEXT = 2000;

QString Key(const char* name) { return QString::fromLatin1(name); }

// The blocks of a prompt: a string is one text block.
QJsonArray BlocksOf(const QJsonValue& prompt) {
    if (prompt.isArray()) {
        // An image keeps its base64 `data` (as the adapter gives it) up to
        // the size of a picture; the feed writes it to a file.
        QJsonArray blocks;
        for (const QJsonValue block : prompt.toArray()) {
            const QJsonObject object = block.toObject();
            const QString type = object.value(Key("type")).toString();
            QJsonObject kept{{Key("type"), type}};
            const QJsonObject source = object.value(Key("source")).toObject();
            const QString data = source.value(Key("data")).toString();
            if (type == QStringLiteral("image") &&
                data.size() <= MAX_PICTURE_BYTES * 4 / 3 + 4) {
                kept.insert(Key("data"), data);
                kept.insert(Key("mimeType"), source.value(Key("media_type")));
            }
            blocks.append(type == QStringLiteral("text") ? block
                                                         : QJsonValue(kept));
        }
        return blocks;
    }
    if (prompt.isString() && !prompt.toString().isEmpty()) {
        return {QJsonObject{{Key("type"), QStringLiteral("text")},
                            {Key("text"), prompt.toString()}}};
    }
    return {};
}

// The text of a user record's content, task notifications and empty text
// being no text.
bool HasText(const QJsonValue& content) {
    QStringList texts;
    if (content.isString()) {
        texts.append(content.toString());
    }
    for (const QJsonValue block : content.toArray()) {
        if (block.toObject().value(Key("type")).toString() ==
            QStringLiteral("text")) {
            texts.append(block.toObject().value(Key("text")).toString());
        }
    }
    return std::ranges::any_of(texts, [](const QString& text) {
        return !text.isEmpty() &&
               !text.startsWith(QStringLiteral("<task-notification"));
    });
}

// The string that follows `marker` in `line`, up to the next quote; ids and
// mode names carry no escapes.
QString After(QByteArrayView line, QByteArrayView marker) {
    const qsizetype at = line.indexOf(marker);
    if (at < 0) {
        return {};
    }
    const QByteArrayView rest = line.sliced(at + marker.size());
    return QString::fromUtf8(
        rest.first(std::max<qsizetype>(0, rest.indexOf('"'))));
}

// The integer that follows `marker` in `text`; `fallback` when there is none.
qint64 NumberAfter(QByteArrayView text, QByteArrayView marker,
                   qint64 fallback = 0) {
    const qsizetype at = text.indexOf(marker);
    if (at < 0) {
        return fallback;
    }
    const QByteArrayView rest = text.sliced(at + marker.size());
    qsizetype end = 0;
    while (end < rest.size() && rest[end] >= '0' && rest[end] <= '9') {
        ++end;
    }
    bool ok = false;
    const qint64 value = rest.first(end).toLongLong(&ok);
    return ok ? value : fallback;
}

// The table of `/context` has about ten short rows.
constexpr std::size_t MAX_CATEGORIES = 32;
constexpr qsizetype MAX_CATEGORY_TEXT = 64;
// Of the output of a command that changed nothing, as much as the chat shows.
constexpr qsizetype MAX_REPLY_TEXT = 200;

}  // namespace

void QueuedPrompts::Reset() {
    Prompts_.clear();
    Waiting_.clear();
    Absorbed_.clear();
    Model_.clear();
    Mode_.clear();
    Effort_.clear();
    ModelReply_ = {};
    EffortReply_ = {};
    Categories_ = {};
    CommandUuid_.clear();
    SwitchedModel_.clear();
    Usage_.reset();
    WideWindow_ = false;
    Compacted_ = false;
    Turns_ = 0;
    Received_ = 0;
    Compactions_ = 0;
    Work_.Clear();
    Skills_.clear();
    Collecting_ = false;
    Offset_ = 0;
}

const std::vector<QueuedPrompt>& QueuedPrompts::Scan(const QString& path) {
    struct stat info{};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0) {
        Reset();
        Inode_ = 0;
        return Prompts_;
    }
    const auto inode = static_cast<unsigned long long>(info.st_ino);
    if (inode != Inode_ || info.st_size < Offset_) {
        Reset();
        Inode_ = inode;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(Offset_)) {
        return Prompts_;
    }
    // `rest` is the start of a line that the chunks have not finished.
    // shortcut: a line over MAX_LINE_LENGTH is skipped, as the adapter cannot
    // read it either; such a file is TooLarge in the chat anyway.
    QByteArray rest;
    bool skipping = false;
    // Bytes of the unfinished line, kept in `rest` or skipped.
    std::int64_t partial = 0;
    std::int64_t consumed = 0;
    for (;;) {
        const QByteArray chunk = file.read(CHUNK_BYTES);
        if (chunk.isEmpty()) {
            break;
        }
        qsizetype from = 0;
        for (;;) {
            const qsizetype end = chunk.indexOf('\n', from);
            if (end < 0) {
                break;
            }
            // A line that ends in the chunk where it passes the limit too.
            skipping |= rest.size() + (end - from) > MAX_LINE_LENGTH;
            if (skipping) {
                // Nothing of this line is read.
            } else if (rest.isEmpty()) {
                Feed(QByteArrayView(chunk).sliced(from, end - from));
            } else {
                rest.append(chunk.constData() + from, end - from);
                Feed(rest);
            }
            consumed += partial + (end - from) + 1;
            partial = 0;
            rest.clear();
            skipping = false;
            from = end + 1;
        }
        partial += chunk.size() - from;
        if (!skipping) {
            rest.append(chunk.constData() + from, chunk.size() - from);
            if (rest.size() > MAX_LINE_LENGTH) {
                rest.clear();
                skipping = true;
            }
        }
    }
    Offset_ += consumed;
    return Prompts_;
}

QStringList QueuedPrompts::TakeWarnings() {
    QStringList warnings = Unknown_.Take();
    warnings.append(Work_.TakeWarnings());
    return warnings;
}

void QueuedPrompts::NoteKinds(QByteArrayView line) {
    // The record types and attachment types of Claude Code 2.1.346.
    static const QSet<QString> RECORDS{
        "user", "assistant", "attachment", "system", "queue-operation",
        "api-request", "api-request-blob", "api-request-shape",
        "api-request-route", "ai-title", "agent-name", "mode",
        "permission-mode", "pr-link", "atis-latch", "last-prompt", "relocated",
        "worktree-state", "file-history-snapshot", "file-history-delta",
        "tools-used",
        // Nothing in them for the chat.
        "cost-state", "isolation-latch", "custom-title", "agent-setting"};
    static const QSet<QString> ATTACHMENTS{
        "queued_command", "prompt_snapshot", "deferred_tools_delta",
        "hook_success", "task_reminder", "nested_memory", "environment",
        "instructions", "model", "auto_mode", "date", "hook_additional_context",
        "agent_listing_delta", "mcp_instructions_delta", "skill_listing",
        "session_context", "remote_session_change", "edited_text_file",
        "silent_turn_reminder", "deferred_tools_record",
        "compact_file_reference", "total_tokens_reminder", "task_status",
        "thinking_drop", "read_truncation_notice", "plan_mode",
        // Nothing in them for the chat.
        "file", "command_permissions", "critical_system_reminder",
        "invoked_skills", "hook_cancelled", "plan_mode_exit",
        "hook_non_blocking_error", "hook_permission_decision"};
    // A record outside the chain starts with its type. shortcut: a record
    // with a parent has its type among many keys, which is not found without
    // a parse; only its attachment type is read, by the marker. Do it by a
    // parse if a type of such records shows up that matters.
    static constexpr QByteArrayView RECORD = "{\"type\":\"";
    static constexpr QByteArrayView ATTACHMENT = "\"attachment\":{\"type\":\"";
    if (line.startsWith(RECORD)) {
        const QString type = After(line, RECORD);
        if (!RECORDS.contains(type)) {
            Unknown_.Note(QStringLiteral("record type"), type.toUtf8());
        }
    } else if (line.startsWith("{\"parentUuid\"") &&
               line.contains(ATTACHMENT)) {
        const QString type = After(line, ATTACHMENT);
        if (!ATTACHMENTS.contains(type)) {
            Unknown_.Note(QStringLiteral("attachment type"), type.toUtf8());
        }
    }
}

void QueuedPrompts::DropWaiting(const QString& text, bool anyIfNone) {
    qsizetype at = Waiting_.indexOf(text.left(MAX_WAITING_TEXT));
    if (at < 0 && anyIfNone && !Waiting_.isEmpty()) {
        at = 0;
    }
    if (at >= 0) {
        Waiting_.removeAt(at);
    }
}

// The queue of Claude Code 2.1.346: `enqueue` has the text in `content`;
// `remove` with `absorbed_mid_turn` names the command, whose `queued_command`
// attachment follows; `popAll` and `remove` with `agent_stopped` empty it for
// the person. `dequeue` has neither text nor id, so it is not read: the user
// record with `promptSource: "queued"` (FeedUserSource) says what was taken.
void QueuedPrompts::FeedQueueOperation(QByteArrayView line) {
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const QString operation = record.value(Key("operation")).toString();
    const QJsonValue content = record.value(Key("content"));
    if (operation == QStringLiteral("enqueue")) {
        // Task notifications and peer messages use the same queue.
        const QString text = content.toString();
        if (!content.isString() || text.trimmed().isEmpty() ||
            text.startsWith(QStringLiteral("<task-notification")) ||
            text.startsWith(QStringLiteral("<agent-message"))) {
            return;
        }
        ++Received_;
        Waiting_.append(text.left(MAX_WAITING_TEXT));
        if (Waiting_.size() > MAX_WAITING) {
            Waiting_.removeFirst();
        }
    } else if (operation == QStringLiteral("popAll")) {
        Waiting_.clear();
    } else if (operation == QStringLiteral("remove")) {
        const QString reason = record.value(Key("reason")).toString();
        const QString command = record.value(Key("commandUuid")).toString();
        if (reason == QStringLiteral("agent_stopped")) {
            Waiting_.clear();
        } else if (reason == QStringLiteral("absorbed_mid_turn") &&
                   !command.isEmpty() && content.isString()) {
            if (Absorbed_.size() >= MAX_WAITING) {
                Absorbed_.clear();
            }
            Absorbed_.insert(command, content.toString());
        }
    }
}

// A user record says where its prompt came from: `queued` is one taken from
// the queue at the end of a turn, `typed` one sent to an idle session.
void QueuedPrompts::FeedUserSource(QByteArrayView line) {
    const QString source = After(line, "\"promptSource\":\"");
    if (source == QStringLiteral("typed")) {
        ++Received_;
        Waiting_.clear();
        Absorbed_.clear();
    } else if (source == QStringLiteral("queued")) {
        const QJsonObject record =
            QJsonDocument::fromJson(line.toByteArray()).object();
        const QString origin = record.value(Key("origin"))
                                   .toObject()
                                   .value(Key("kind"))
                                   .toString();
        if (!origin.isEmpty() && origin != QStringLiteral("human")) {
            return;
        }
        const QJsonValue content =
            record.value(Key("message")).toObject().value(Key("content"));
        QString text = content.toString();
        for (const QJsonValue block : content.toArray()) {
            if (block.toObject().value(Key("type")).toString() ==
                QStringLiteral("text")) {
                text += block.toObject().value(Key("text")).toString();
            }
        }
        DropWaiting(text, true);
    }
}

// Claude Code writes a command and its output as `user` records; the menu of
// `/model` writes `system` ones.
void QueuedPrompts::FeedCommandReply(QByteArrayView line) {
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const QString type = record.value(Key("type")).toString();
    const bool system = type == QStringLiteral("system") &&
                        record.value(Key("subtype")).toString() ==
                            QStringLiteral("local_command");
    if ((!system && type != QStringLiteral("user")) ||
        record.value(Key("isSidechain")).toBool()) {
        return;
    }
    const QString content =
        (system ? record : record.value(Key("message")).toObject())
            .value(Key("content"))
            .toString();
    const bool effort = content.startsWith(
        QStringLiteral("<command-name>/effort</command-name>"));
    if (effort || content.startsWith(
                      QStringLiteral("<command-name>/model</command-name>"))) {
        CommandUuid_ = record.value(Key("uuid")).toString();
        CommandIsEffort_ = effort;
        return;
    }
    static const QString OPEN = QStringLiteral("<local-command-stdout>");
    if (CommandUuid_.isEmpty() ||
        record.value(Key("parentUuid")).toString() != CommandUuid_ ||
        !content.startsWith(OPEN)) {
        return;
    }
    CommandUuid_.clear();
    QString said = content.sliced(OPEN.size());
    if (const qsizetype end =
            said.lastIndexOf(QStringLiteral("</local-command-stdout>"));
        end >= 0) {
        said.truncate(end);
    }
    static const QRegularExpression ESCAPES(QStringLiteral(
        "\\x1b(\\[[0-?]*[ -/]*[@-~]|\\][^\\x07\\x1b]*(\\x07|\\x1b\\\\)?|.)"));
    static const QRegularExpression CONTROLS(
        QStringLiteral("[\\x00-\\x1f\\x7f-\\x9f]"));
    said = said.remove(ESCAPES).simplified().remove(CONTROLS);

    // No name without the back quotes: where it ends is not known.
    static const QRegularExpression MODEL(
        QStringLiteral("^Set model to (?:`([^`]+)`)?"));
    static const QRegularExpression EFFORT(QStringLiteral(
        "^(?:Set effort level to|Effort level set to) ([a-z]+)"));
    const auto match = (CommandIsEffort_ ? EFFORT : MODEL).match(said);
    CommandReply& reply = CommandIsEffort_ ? EffortReply_ : ModelReply_;
    reply = {reply.Count + 1, !match.hasMatch(), match.captured(1)};
    if (reply.Failed) {
        if (said.size() > MAX_REPLY_TEXT) {
            // Not in the middle of a surrogate pair.
            qsizetype length = MAX_REPLY_TEXT - 1;
            if (said.at(length - 1).isHighSurrogate()) {
                --length;
            }
            said = said.first(length) + QChar(0x2026);
        }
        reply.Value = said;
    } else if (!CommandIsEffort_) {
        SwitchedModel_ = reply.Value;
    } else {
        // `auto` stays until the next answer says which level it gave.
        Effort_ = reply.Value;
    }
}

// The first `| Category | Tokens | Percentage |` table of the record. What is
// not in the context is left out: the tools that are loaded on demand
// (`(deferred)`), the free space and the buffer of the compaction.
void QueuedPrompts::FeedContextUsage(QByteArrayView line) {
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const QString content = record.value(Key("message"))
                                .toObject()
                                .value(Key("content"))
                                .toString();
    if (record.value(Key("type")).toString() != QStringLiteral("user") ||
        !record.value(Key("isMeta")).toBool() ||
        record.value(Key("isSidechain")).toBool() ||
        !content.startsWith(QStringLiteral("## Context Usage"))) {
        return;
    }
    ++Categories_.Count;
    std::vector<ContextCategory> rows;
    bool inTable = false;
    for (const QString& text : content.split(u'\n')) {
        const QStringList cells = text.split(u'|');
        const bool row = text.startsWith(u'|') && cells.size() == 5;
        if (!inTable) {
            inTable = row && cells[1].trimmed() == Key("Category") &&
                      cells[2].trimmed() == Key("Tokens") &&
                      cells[3].trimmed() == Key("Percentage");
            continue;
        }
        if (!row || rows.size() >= MAX_CATEGORIES) {
            break;
        }
        const QString name = cells[1].trimmed();
        const QString tokens = cells[2].trimmed();
        if (name.startsWith(u'-') || name.isEmpty() || tokens.isEmpty() ||
            name.endsWith(QStringLiteral("(deferred)")) ||
            name == Key("Free space") || name == Key("Autocompact buffer")) {
            continue;
        }
        rows.push_back({.Name = name.left(MAX_CATEGORY_TEXT),
                        .Tokens = tokens.left(MAX_CATEGORY_TEXT)});
    }
    Categories_.Failed = rows.empty();
    if (!Categories_.Failed) {
        Categories_.Rows = std::move(rows);
        const QDateTime at = QDateTime::fromString(
            record.value(Key("timestamp")).toString(), Qt::ISODateWithMs);
        Categories_.At = at.isValid() ? at.toSecsSinceEpoch() : 0;
    }
}

void QueuedPrompts::Feed(QByteArrayView line) {
    NoteKinds(line);
    Work_.Feed(line);
    if (line.startsWith("{\"type\":\"queue-operation\"")) {
        FeedQueueOperation(line);
        return;
    }
    if (line.contains("\"promptSource\":\"") &&
        line.contains("\"type\":\"user\"")) {
        FeedUserSource(line);
    }
    // A slash command that was run has no `promptSource`.
    if (line.contains("<command-name>") && line.contains("\"type\":\"user\"")) {
        const QJsonObject record =
            QJsonDocument::fromJson(line.toByteArray()).object();
        const QString content = record.value(Key("message"))
                                    .toObject()
                                    .value(Key("content"))
                                    .toString();
        if (record.value(Key("type")).toString() == QStringLiteral("user") &&
            !record.value(Key("isMeta")).toBool() &&
            !record.value(Key("isSidechain")).toBool() &&
            content.startsWith(QStringLiteral("<command-"))) {
            ++Received_;
        }
    }
    // The mode is the last `permissionMode` of a `permission-mode` record or
    // of a `user` one: some sessions have only the latter. `"type":"user"`
    // with bare quotes does not occur in an escaped string of a tool result.
    // shortcut: a `permissionMode` in a nested object of such a line would
    // count; Claude Code writes none there.
    const bool modeRecord = line.startsWith("{\"type\":\"permission-mode\"");
    if (modeRecord || line.contains("\"type\":\"user\"")) {
        if (const QString mode = After(line, "\"permissionMode\":\"");
            !mode.isEmpty()) {
            Mode_ = mode;
        }
        if (modeRecord) {
            return;
        }
    }
    // shortcut: Claude Code writes `model` first in `message`; a line with
    // another order shows no model. A subagent's messages and the synthetic
    // ones (`<synthetic>`, errors and interrupts) are not the session's.
    if (line.contains("\"message\":{\"model\":\"") &&
        !line.contains("\"isSidechain\":true")) {
        if (const QString model = After(line, "\"message\":{\"model\":\"");
            !model.isEmpty() && model != QStringLiteral("<synthetic>")) {
            Model_ = model;
            SwitchedModel_.clear();
            ++Turns_;
            // The field comes after `message`, and so after the last
            // `"type":"assistant"`; the input of a tool, which is before it,
            // may have a key of the same name. A parse of each record would
            // make the read of a big transcript a third slower.
            const qsizetype type = line.lastIndexOf("\"type\":\"assistant\"");
            Effort_ = type < 0 ? QString()
                               : After(line.sliced(type), "\"effort\":\"");
            // shortcut: the keys are found after `"usage":{` by name, as
            // Claude Code writes them; a line with another shape gives none.
            if (const qsizetype at = line.indexOf("\"usage\":{"); at >= 0) {
                const QByteArrayView usage = line.sliced(at);
                Compacted_ = false;
                Usage_ = TokenUsage{
                    .Input = NumberAfter(usage, "\"input_tokens\":"),
                    .Output = NumberAfter(usage, "\"output_tokens\":"),
                    .CacheCreation =
                        NumberAfter(usage, "\"cache_creation_input_tokens\":"),
                    .CacheRead =
                        NumberAfter(usage, "\"cache_read_input_tokens\":")};
                WideWindow_ =
                    WideWindow_ ||
                    Usage_->Input + Usage_->CacheCreation + Usage_->CacheRead >
                        200'000;
            }
        }
    }
    if (line.contains("<command-name>/model<") ||
        line.contains("<command-name>/effort<") ||
        (!CommandUuid_.isEmpty() && line.contains("<local-command-stdout>"))) {
        FeedCommandReply(line);
    }
    // With bare quotes: not in a string of a tool result.
    if (line.contains("\"content\":\"## Context Usage")) {
        FeedContextUsage(line);
    }
    if (line.contains("\"subtype\":\"compact_boundary\"")) {
        Categories_.Rows.clear();
        Categories_.At = 0;
        ++Compactions_;
        Compacted_ = true;
    }
    if (line.contains("\"type\":\"skill_listing\"")) {
        FeedSkillListing(line);
        return;
    }
    if (!Collecting_ && !line.contains("queued_command")) {
        return;
    }
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const QString type = record.value(Key("type")).toString();
    if (type == QStringLiteral("attachment")) {
        const QJsonObject attachment =
            record.value(Key("attachment")).toObject();
        const QString uuid = record.value(Key("uuid")).toString();
        if (const auto it = Absorbed_.constFind(
                attachment.value(Key("source_uuid")).toString());
            it != Absorbed_.cend()) {
            DropWaiting(it.value(), false);
            Absorbed_.erase(it);
        } else if (const QJsonValue prompt = attachment.value(Key("prompt"));
                   prompt.isString()) {
            // The attachment before its `remove`: no Queued bubble stays.
            DropWaiting(prompt.toString(), false);
        }
        // Task notifications and the prompts of other sessions are no
        // message of the person.
        if (attachment.value(Key("type")).toString() !=
                QStringLiteral("queued_command") ||
            attachment.value(Key("commandMode")).toString() !=
                QStringLiteral("prompt") ||
            attachment.value(Key("origin"))
                    .toObject()
                    .value(Key("kind"))
                    .toString() != QStringLiteral("human") ||
            record.value(Key("isSidechain")).toBool() || uuid.isEmpty()) {
            return;
        }
        QJsonArray blocks = BlocksOf(attachment.value(Key("prompt")));
        if (blocks.isEmpty()) {
            return;
        }
        // Claude Code 2.1.3xx writes `source_uuid` on the attachment, and the
        // adapter then gives the prompt as `user_message_chunk` under that id
        // (not the uuid of the record): the prompt is shown once only if both
        // use the same id.
        const QString source = attachment.value(Key("source_uuid")).toString();
        Prompts_.push_back({.Uuid = source.isEmpty() ? uuid : source,
                            .Blocks = std::move(blocks),
                            .Keys = {}});
        // shortcut: a prompt of a branch that a rewind dropped is shown too,
        // as the chain of `parentUuid` is not built; do it if a rewind shows
        // up in practice.
        Collecting_ = true;
        return;
    }
    if (!Collecting_) {
        return;
    }
    QSet<QString>& keys = Prompts_.back().Keys;
    const QJsonObject message = record.value(Key("message")).toObject();
    const QJsonValue content = message.value(Key("content"));
    bool shown = false;
    if (type == QStringLiteral("assistant")) {
        if (const QString id = message.value(Key("id")).toString();
            !id.isEmpty()) {
            keys.insert(id);
        }
        for (const QJsonValue entry : content.toArray()) {
            const QJsonObject block = entry.toObject();
            const QString kind = block.value(Key("type")).toString();
            // TodoWrite comes as a `plan`, with no id to place a prompt by.
            if (kind == QStringLiteral("tool_use") &&
                block.value(Key("name")).toString() !=
                    QStringLiteral("TodoWrite")) {
                keys.insert(block.value(Key("id")).toString());
                shown = true;
            } else if (kind == QStringLiteral("text")) {
                shown |= !block.value(Key("text")).toString().isEmpty();
            } else if (kind == QStringLiteral("thinking")) {
                shown |= !block.value(Key("thinking")).toString().isEmpty();
            }
        }
    } else if (type == QStringLiteral("user") &&
               !record.value(Key("isMeta")).toBool() && HasText(content)) {
        keys.insert(record.value(Key("uuid")).toString());
        shown = true;
    }
    Collecting_ = !shown;
}

void QueuedPrompts::FeedSkillListing(QByteArrayView line) {
    const QJsonObject record =
        QJsonDocument::fromJson(line.toByteArray()).object();
    const QJsonObject attachment = record.value(Key("attachment")).toObject();
    if (attachment.value(Key("type")).toString() !=
            QStringLiteral("skill_listing") ||
        record.value(Key("isSidechain")).toBool()) {
        return;
    }
    QStringList names;
    for (const QJsonValue name : attachment.value(Key("names")).toArray()) {
        names.append(name.toString());
    }
    std::vector<SlashCommand> listed =
        ParseSkillListing(attachment.value(Key("content")).toString(), names);
    // The first listing of a session (or of a context after a compaction) is
    // whole; a later one has the skills that were not listed yet.
    // shortcut: the later listings are taken as additions (the claim comes
    // from the field name `isInitial`, not from a recorded sample); a skill
    // that went away stays until the file is another one.
    if (attachment.value(Key("isInitial")).toBool(true)) {
        Skills_.clear();
    }
    for (SlashCommand& skill : listed) {
        const auto same =
            std::ranges::find(Skills_, skill.Name, &SlashCommand::Name);
        if (same == Skills_.end()) {
            Skills_.push_back(std::move(skill));
        } else {
            *same = std::move(skill);
        }
    }
}

}  // namespace roost::claude
