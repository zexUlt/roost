#pragma once

#include <QByteArrayView>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <expected>
#include <optional>

// The dialogs of a session that the chat answers through the
// `PermissionRequest` hook of the roost plugin of Claude Code (design.md §7,
// "Диалоги в чате"). Functions over the JSON of the hook: the request the
// helper passes, the card the window shows (that of a Write looks at the disk),
// and the decision the person's answer makes.
namespace roost::claude {

// The longest text of a card field (a command, one side of a diff, a plan). A
// request with a longer one gets no card: Allow would allow what the card does
// not show.
inline constexpr int MAX_CARD_TEXT = 20'000;
// The longest text of the whole card (the sum of its fields): a MultiEdit of
// five big edits fits every field and still makes a card that takes seconds to
// draw. Over it: no card, as for a field.
inline constexpr int MAX_CARD_TOTAL = 50'000;

// The card of a `PermissionRequest` input, or nullopt when the input is not
// one (no `session_id`, `tool_name` or `tool_input` object) or has a text over
// MAX_CARD_TEXT or texts over MAX_CARD_TOTAL together:
//   {kind: permission | question | plan, tool, summary, description?,
//    noSandbox?, inBackground? (a Bash with those flags on),
//    replaceAll? (an edit of every occurrence),
//    replacesFile? | mayReplaceFile? (a Write over a file that is there, or
//    where the backend does not look),
//    diffs?: [{path, oldText, newText}],
//    suggestions: [string: "<behavior> <rule> in <destination>"],
//    questions?: [{question, header, multiSelect, options: [{label,
//    description}]}], plan?}
// `id` is added by the caller.
std::optional<QJsonObject> CardOfRequest(const QJsonObject& request);

// The output the hook prints for the answer of the person, or the reason the
// answer is not one for this request (a question needs every question
// answered). `answer` is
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

// The words of the shell command that runs the helper: the helper itself, or,
// in an AppImage (`appImage` is its path, empty elsewhere), `<appImage>
// --claude-hook`: the mount the helper sits in is another one on every run.
QStringList HookCommand(const QString& hook, const QString& appImage);

// Copies the marketplace of the package at `source` to `target` (emptied
// first), with the token `@HOOK_COMMAND@` of its hooks.json replaced by
// `command` (HookCommand), every word in single quotes: the copy that Claude
// Code installs from has no way to find the package otherwise. An executable
// file stays one.
std::expected<void, QString> PrepareMarketplace(const QString& source,
                                                const QStringList& command,
                                                const QString& target);

// Whether the installed copy `copy` is what PrepareMarketplace would write
// now from `source` with `command`: the same files (extra hidden ones, `Icon\r`
// and any `.DS_Store` apart), contents and executable bits. True when `source`
// or `copy` is not there (the state is then what `claude plugin list` says).
bool CopyIsCurrent(const QString& source, const QStringList& command,
                   const QString& copy);

// Whether the helper that the hook command of the hooks.json at `path` runs
// is there. True when the file is not there or not readable: that is not a
// command that is gone (the state is then what `claude plugin list` says).
bool HookCommandExists(const QString& path);

// Whether the output of `claude plugin list --json` has PLUGIN_ID; nullopt
// when it is not a JSON array.
std::optional<bool> PluginInstalled(QByteArrayView listJson);

}  // namespace roost::claude
