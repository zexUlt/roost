#pragma once

#include <QString>
#include <QVariantList>

namespace roost::chat {

// The hunks of a unified diff, for the delegates of the chat. The file headers
// (`diff --git`, `---`, `+++`, `index`) outside a hunk are skipped; the hunks
// of all the files of a multi-file diff go into one list, in order. A hunk is
// a map `{header, oldStart, oldCount, newStart, newCount, lines}`, `header`
// the whole `@@ ... @@` line, and a line is `{kind, text, oldLine, newLine}`
// with `kind` one of "context", "add", "del" and the number 0 on the side the
// line is not on. A hunk ends when its counts are used up, so a deleted line
// that reads `-- x` is not taken for a file header. Inside a hunk an empty
// line counts as context; `\ No newline at end of file` and any other line
// that does not fit the counts are dropped. Text without a hunk gives an empty
// list.
QVariantList ParseUnifiedDiff(const QString& diff);

// The hunks of the change of `oldText` into `newText`, for an agent that gives
// the two texts and no patch (the `diff` of ACP): an empty list when the texts
// are the same, else one hunk of the same shape as above. The lines both texts
// start with and end with are cut off but for up to three on each side as
// context; what is between them is shown deleted, then added. The texts have no
// line numbers (they are fragments, not files), so `header` is empty and all
// the numbers are 0. A text that is missing is "": a new or overwritten file
// has no `oldText` and every line is added.
QVariantList DiffOfTexts(const QString& oldText, const QString& newText);

}  // namespace roost::chat
