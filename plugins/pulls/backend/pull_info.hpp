#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <optional>

namespace roost::pulls {

// The `--json` fields `gh pr view` is asked for.
inline const QString GH_FIELDS =
    QStringLiteral("number,state,url,statusCheckRollup,reviewDecision");

// The pull request of a branch as the plugin publishes it (design.md §5):
//
//   {"number": 12, "state": "open"|"merged"|"closed",
//    "url": "https://...", "checks": "none"|"pending"|"passing"|"failing",
//    "review": ""|"approved"|"changes_requested"|"review_required",
//    "branch": "<branch>"}
//
// `checks` is summed up over statusCheckRollup: failing if any check failed,
// timed out, was cancelled or needs an action (a check run's conclusion, a
// status context's state of FAILURE or ERROR); else pending if any is not
// finished; else passing; none for an empty list. nullopt for text that is no
// pull request of gh: a number that is not positive, a missing url.
std::optional<QJsonObject> ParsePull(const QByteArray& json,
                                     const QString& branch);

// Whether the stderr of a failed `gh pr view` says that the branch has no
// pull request, which is no failure.
bool SaysNoPull(const QString& standardError);

}  // namespace roost::pulls
