#pragma once

#include <QByteArrayView>
#include <QJsonObject>
#include <QString>

#include <expected>
#include <optional>

// The dialogs of a session that the chat answers through the
// `PermissionRequest` hook of the roost plugin of Claude Code (design.md §7,
// "Диалоги в чате"). Pure functions over the JSON of the hook: the request the
// helper passes, the card the window shows, and the decision the person's
// answer makes.
namespace roost::claude {

// The longest text of a card field (a command, one side of a diff, a plan).
inline constexpr int MAX_CARD_TEXT = 20'000;

// The card of a `PermissionRequest` input, or nullopt when the input is not
// one (no `session_id`, `tool_name` or `tool_input` object):
//   {kind: permission | question | plan, tool, summary, description?,
//    diffs?: [{path, oldText, newText, truncated}], suggestions: [string],
//    questions?: [{question, header, multiSelect, options: [{label,
//    description}]}], plan?}
// `id` is added by the caller.
std::optional<QJsonObject> CardOfRequest(const QJsonObject& request);

// The output the hook prints for the answer of the person, or the reason the
// answer is not one for this request. `answer` is
//   permission: {choice: allow | allowAlways | deny, message?}
//   question:   {choice: submit, answers: {<question>: <text>}}
//   plan:       {choice: approve | keepPlanning, message?}
// allowAlways carries the `permission_suggestions` of the request as they
// came, and nothing else is ever put into `updatedPermissions`.
std::expected<QJsonObject, QString> DecisionOfAnswer(const QJsonObject& request,
                                                     const QJsonObject& answer);

// The plugin of Claude Code that carries the hook: `roost` of the marketplace
// `roost`.
inline constexpr const char* PLUGIN_ID = "roost@roost";
inline constexpr const char* MARKETPLACE_NAME = "roost";

// Copies the marketplace of the package at `source` to `target` (emptied
// first), with the token `@HOOK_COMMAND@` of its hooks.json replaced by the
// path of the helper `hook`: the copy that Claude Code installs from has no
// way to find the package otherwise.
std::expected<void, QString> PrepareMarketplace(const QString& source,
                                                const QString& hook,
                                                const QString& target);

// Whether the output of `claude plugin list --json` has PLUGIN_ID; nullopt
// when it is not a JSON array.
std::optional<bool> PluginInstalled(QByteArrayView listJson);

}  // namespace roost::claude
