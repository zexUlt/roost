#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <optional>

namespace roost::pulls {

// The `--json` fields `gh pr view` is asked for.
inline const QString GH_FIELDS = QStringLiteral(
    "number,title,state,isDraft,statusCheckRollup,reviewDecision,url,"
    "mergedAt,closedAt");

// A pull request as the plugin publishes it (design.md §5):
//
//   {"number": 12, "title": "...", "state": "open"|"merged"|"closed",
//    "draft": false, "url": "https://...",
//    "checks": "none"|"pending"|"passing"|"failing",
//    "review": ""|"approved"|"changes_requested"|"review_required"}
//
// `checks` is summed up over statusCheckRollup: failing if any check failed,
// timed out, was cancelled or needs an action (a check run's conclusion, a
// status context's state of FAILURE or ERROR); else pending if any is not
// finished; else passing; none for an empty list.
struct ParsedPull {
    QJsonObject Pull;
    // Milliseconds since the epoch when it was merged or closed (mergedAt for
    // a merged one, else closedAt); the time of the parse if gh tells none;
    // 0 while it is open.
    qint64 EndedAt = 0;
};

// nullopt for text that is no pull request of gh: a number that is not
// positive, a missing url.
std::optional<ParsedPull> ParsePull(const QByteArray& json);

}  // namespace roost::pulls
