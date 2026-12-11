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

}  // namespace roost::chat
