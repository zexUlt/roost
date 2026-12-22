#pragma once

#include <QString>
#include <QStringList>

namespace roost::sessions {

// The directory a user typed for a new session, checked: `Path` is the
// expansion of `~` and `~/…` against the home directory and `Problem` the
// reason it cannot be the directory of a session, empty when it can.
struct DirectoryCheck {
    QString Path;
    QString Problem;
};

// The path must be absolute after the expansion and name an existing
// directory the agent can use (exists, is a directory, readable and
// executable for the user, as the claude adapter requires). The text as typed
// is the path when it names an existing one, else the text without surrounding
// blanks. A stat and access(2) checks run in the calling (GUI) thread on every
// call, so a hung mount blocks the window for that time.
DirectoryCheck CheckDirectory(const QString& typed);

// The completion of the last path component of a typed path, as bash does it.
// `Text` is the typed text with the component completed: to the whole name and
// a trailing `/` when one directory matches, to the common prefix of the
// matches when several do, the typed text itself when nothing can be added.
// `Candidates` are the names of the matching directories, sorted. Only
// directories match, case-sensitively; a name starting with `.` matches only a
// component that starts with `.`. A path that is not absolute and does not
// start with `~` has no candidates; the text of an existing directory typed
// whole, with no `/` after it, is not completed (Tab then leaves the field); a
// bare `~` becomes `~/`.
// At most MAX_SCANNED_ENTRIES entries of the directory are read, files and
// directories alike; `Truncated` is set when there were more, and then the
// result is incomplete: `Text` may not be taken as the only match. Reads the
// directory: call it off the GUI thread.
struct DirectoryCompletion {
    QString Text;
    QStringList Candidates;
    bool Truncated = false;
};

constexpr int MAX_SCANNED_ENTRIES = 5000;

DirectoryCompletion CompleteDirectory(const QString& typed);

// `home` itself or a path under it, as a prefix of `path` that ends at a
// separator or at the end of the path.
bool IsUnder(const QString& path, const QString& home);

// The path as the input shows it: the home directory as `~`.
QString ShownDirectory(const QString& path);

}  // namespace roost::sessions
