#pragma once

#include <QSet>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <vector>

// The rows of the sessions list (design.md §6) as a pure function: sessions
// and the state of the view in, headers and sessions out. No store, no Qt
// model; the list model and the store document build on it.
namespace roost::sessions {

// One session as the list sees it. Unread, Ranked, Category, Name and Archived
// come from the list's own state; the rest from `sessions.list`.
struct SessionEntry {
    QString Agent;
    QString Id;
    // The adapter's title.
    QString AgentTitle;
    // The name the user gave; empty if none.
    QString Name;
    QString State;
    QString Cwd;
    qint64 StartedAt = 0;
    // When roostd saw the session start waiting, ms since the epoch; 0 if it
    // did not say.
    qint64 WaitingSince = 0;
    // When the session was last active, ms since the epoch; 0 if the listing
    // did not say. Orders the Recent mode, never shown.
    qint64 ActiveAt = 0;
    // The process is gone, or was during this wait; it waits behind the live
    // ones.
    bool Ended = false;
    // "" is uncategorized.
    QString Category;
    // Shown as unread: already not working and not opened. Drives the Unread
    // tab, the counts and the display, never the order.
    bool Unread = false;
    // Ranks the session as unread for the order only: it moves the group up
    // and the session to the top of its group. The caller keeps it frozen
    // (renewed only when a new unread appears), so that a session just read
    // does not jump under the cursor. Not computed here.
    bool Ranked = false;
    bool Archived = false;
};

enum class ETab { All, Active, Unread };

// How the list orders the sessions. Category groups them under headers; the
// other two are flat (session rows only): Waiting puts the sessions that
// wait first, the longest wait on top (the ended ones below the live); Recent
// the latest activity first.
enum class ESort { Category, Waiting, Recent };

struct ViewState {
    ETab Tab = ETab::All;
    ESort Sort = ESort::Category;
    // Words, all of which must be found; empty shows everything.
    QString Query;
    // Archived sessions are shown instead of the others.
    bool ViewArchive = false;
    // Key of the opened session ("agent/id"); empty if none. It stays in
    // the Active and Unread tabs.
    QString Opened;
    // Categories in the order they were pinned; "" is uncategorized.
    QStringList Pinned;
    QSet<QString> Folded;
};

enum class ERowKind { Header, Session };

struct Row {
    ERowKind Kind = ERowKind::Session;
    // "agent/id" for a session, "header:<category>" for a header.
    QString Key;
    QString Category;

    // Session rows.
    QString Agent;
    QString Id;
    // The given name, else the adapter's title.
    QString Title;
    QString AgentTitle;
    QString State;
    QString Cwd;
    qint64 StartedAt = 0;
    qint64 WaitingSince = 0;
    bool Unread = false;
    bool IsOpen = false;
    bool Archived = false;

    // Header rows: the sessions of the group, folded ones included.
    int Count = 0;
    int UnreadCount = 0;
    bool Folded = false;
    bool Pinned = false;
    // The first unpinned header right after a pinned category: the list draws
    // a line above it.
    bool StartsUnpinned = false;

    bool operator==(const Row&) const = default;
};

// Sessions of the current archive view, before the tab and the query.
struct TabCounts {
    int All = 0;
    int Active = 0;
    int Unread = 0;

    bool operator==(const TabCounts&) const = default;
};

struct RowsResult {
    std::vector<Row> Rows;
    TabCounts Counts;
};

// The title the list shows: the name the user gave, else the adapter's.
QString TitleOf(const SessionEntry& session);

// The word of the state that the row shows: "waiting" for "blocked" and
// "needs_input", else the state itself (SessionsPanel.stateWord).
QString StateWord(const QString& state);

// How long a session has waited, as the second line of its row says it:
// "waiting < 1 min", "waiting 12 min", "waiting 2 h" (the unit is floored, no
// days). A `sinceMs` after `nowMs` (clock skew) reads as under a minute; a
// `sinceMs` of 0 (unknown) is the bare "waiting".
QString WaitingText(qint64 sinceMs, qint64 nowMs);

// The working directory as the second line of a row shows it, the way fish
// shortens it (prompt_pwd): `home` and what is under it become `~`, every
// component but the last is cut to its first character (a hidden one keeps the
// dot: `.c`), the last stays whole. `/usr/local/bin` is `/u/l/bin`,
// `/Users/me/my/long/path` with that home is `~/m/l/path`. A `path` that only
// starts like `home` (`/Users/me2/x`) is not under it. Empty gives empty.
QString ShortPath(const QString& path, const QString& home);

// The session that has waited longest: the smallest `WaitingSince` above 0
// among those not archived, the live ones before the Ended ones, the first in
// `sessions` on a tie; nullptr when none waits (or none says since when). With
// the key of the session that is open: the one that waits next after it, the
// first again after the last, so that the key goes round the queue; the open
// session itself when it is the only one that waits.
const SessionEntry* OldestWaiting(const std::vector<SessionEntry>& sessions,
                                  const QString& openedKey = QString());

// The words of a search text, lower-cased; none for an empty text.
QStringList QueryWords(const QString& query);

// Whether every word is a substring of "title state [state word] category" of
// the session (the category being "uncategorized" for ""; the state word only
// where it differs from the state): the search of the list, so it finds both
// what the row shows and the raw state. The words are those of QueryWords.
bool Matches(const SessionEntry& session, const QStringList& words);

// "agent/id": agent ids hold no '/', so the first one splits the key.
QString SessionKey(const QString& agent, const QString& id);

// Filters by the archive view, the tab and the query (every lower-cased
// word is a substring of "title state category", the category being
// "uncategorized" for ""), groups by category and flattens.
//
// Groups: pinned first in pin order (a category pinned twice takes its last
// place); then by the count of Ranked sessions, descending; the uncategorized
// last among equals; then by name. A group with no session left has no
// header. Inside a group the Ranked come first and the rest keep the order of
// `sessions`. The Unread tab and the counts use Unread, not Ranked. A folded
// category is its header only.
//
// A flat Sort (Waiting, Recent) has no groups, headers, pins or folds: the
// filters above apply as they do, and the sessions that pass them are
// ordered. Waiting: those with a WaitingSince first, in the order of
// OldestWaiting; then the Ranked, then the rest, in the order of `sessions`.
// Recent: by ActiveAt (StartedAt where there is none), the latest first. Ties
// keep the order of `sessions`.
RowsResult BuildRows(const std::vector<SessionEntry>& sessions,
                     const ViewState& view);

}  // namespace roost::sessions
