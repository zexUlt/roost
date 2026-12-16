#pragma once

#include <QString>
#include <QVariantMap>

#include <optional>

namespace roost::chat {

// A whole number as the JSON of the bus gives it: an integer or a double with
// no fraction. A string or a bool is not one.
std::optional<qlonglong> WholeNumber(const QVariant& value);

// The string at `key`, nothing when it is missing or not a string.
std::optional<QString> StringOf(const QVariantMap& map, const char* key);

// True only for a bool `true` at `key`.
bool IsTrue(const QVariantMap& map, const char* key);

// The text of a user item as parts, [{kind, text}], for the bubble: "text",
// "pasted" (what Claude Code wraps in `<pasted_content id="X">` ...
// `</pasted_content id="X">`, the tags and the id left out) and "quote" (a run
// of lines that start with ">", the marker left out). A "pasted" part has
// `parts` of its own ("text" and "quote", no `text`): a paste may be a quote.
// A tag with no pair (no close, or a close with another id) stays in a text
// part as it is. "\r\n" is "\n". The work is bounded: the text is cut at 65536
// characters and the parts at about 64, the rest of the lines is one text part.
QVariantList UserTextParts(const QString& text);

// The text of the parts as the bubble shows it (no tags, no quote marks), one
// part to a line; for the one-line preview of the message.
QString UserTextShown(const QVariantList& parts);

// An item of the list of a chat as the backend sends it (07-agent-adapters.md
// §7 "Chat", "Element"), checked and cut to what the model knows, or nothing
// when it cannot be one: no `id` or `seq`, a `seq` that is not a whole number
// from 0, or a `kind` this model does not know (an item of a newer backend is
// skipped, not shown wrong). Fields it does not know are dropped, a field of
// the wrong type is dropped as if it were not there.
//
// The result has `seq`, `id`, `kind`, `truncated` always, `at` and `parentId`
// when given, and by kind:
//  - user, assistant, thinking, notice: `text` ("" when missing); notice also
//    `level`, "info" unless "error"; user also `parts` (UserTextParts) and
//    `imagePath` when given (the
//    local file of the picture the message carries);
//  - plan: `entries`, a list of {content, status} (pending, in_progress or
//    completed, else pending), the whole plan: each update is a new item at the
//    end, and the old one stays with no `entries` (the model shows no such
//    plan);
//  - tool: `name`, `toolKind` (one of ACP, else "other"), `title`, `input` (a
//    map, {} when missing), `status` (pending, waiting, completed or failed,
//    else "pending"), `output` when given, `diffs`.
// `diffs` is a list of {path, truncated, hunks}: `hunks` come from `patch`
// (ParseUnifiedDiff) or else from `oldText` and `newText` (DiffOfTexts), and
// are empty when the backend cut the diff, so that only its path is shown.
std::optional<QVariantMap> ParseItem(const QVariantMap& raw);

// The `dialog` of a `status` of the backend: the card of a dialog that waits
// for the person (07-agent-adapters.md, "Диалоги в чате"). Empty when it is
// not a card: no `id`, or a `kind` other than permission, question or plan.
// The result has `id`, `kind`, `tool`, `summary`, `description`, `plan`
// (strings, "" when missing), `suggestions` (strings), `questions` ({question,
// header, multiSelect, options: [{label, description}]}) and `diffs`, as the
// diffs of a tool item.
QVariantMap ParseDialog(const QVariantMap& raw);

}  // namespace roost::chat
