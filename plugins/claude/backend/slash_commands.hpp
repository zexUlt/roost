#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>
#include <vector>

// The names that the chat suggests after `/` in its input (design.md §7, "Chat
// Claude"). The chat types into the TUI of Claude Code, so each is a name the
// TUI accepts. Three sources, merged by MergeCommands: the skills of the
// transcript, the commands of the adapter's `available_commands_update`, and a
// short list of the commands of Claude Code that the adapter hides.
namespace roost::claude {

struct SlashCommand {
    // Without the slash; no whitespace.
    QString Name;
    QString Description;
    // The hint of the argument; empty: none.
    QString Hint;
    bool operator==(const SlashCommand&) const = default;
};

// The `content` of a `skill_listing` attachment: lines `- <name>: <text>`
// (`<name>` may hold a colon, `plugin:name`). The description is cut to its
// first line and MAX_DESCRIPTION characters.
std::vector<SlashCommand> ParseSkillListing(const QString& content,
                                            const QStringList& names);

// `params` of a `session/update` notification of the adapter whose update is
// `available_commands_update`: its commands, but the MCP prompts (`mcp:` names)
// and the names that have whitespace. Another update gives nullopt.
std::optional<std::vector<SlashCommand>> ParseAvailableCommands(
    const QJsonObject& params);

// The commands of Claude Code that the adapter hides from its list but the TUI
// runs. Mirrors HIDDEN_BUILT_IN_COMMANDS of claude-agent-acp
// (src/claude-code-commands.ts): `clear`, `fast` and the four that Claude Code
// tags terminal-bound. Revisit it when the adapter version in claude-acp.json
// changes.
const std::vector<SlashCommand>& HiddenBuiltIns();

// The lists one after the other, a name once: the first one wins.
std::vector<SlashCommand> MergeCommands(
    const std::vector<const std::vector<SlashCommand>*>& lists);

// `{name, description, hint?}`
QJsonObject ToJson(const SlashCommand& command);

}  // namespace roost::claude
