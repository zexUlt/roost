#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QFuture>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "common/json_rpc.hpp"
#include "pulls/backend/pull_info.hpp"

namespace roost::pulls {

namespace jsonrpc = plugin::jsonrpc;

struct PullsOptions {
    // How often every session is looked at again.
    std::chrono::milliseconds Interval{300'000};
    // A change of state of a session looks at its pull requests again only if
    // the last look is older than this.
    std::chrono::milliseconds MinAge{30'000};
    // A `gh` that runs longer is killed.
    std::chrono::milliseconds GhTimeout{30'000};
    // A merged or closed pull request stays in the list this long after it was
    // merged or closed (by the time of GitHub), then drops out.
    std::chrono::milliseconds Grace{60'000};
    // `gh` runs at most this many at once, one per pull request.
    int MaxRunning = 4;
    // The wall clock, in milliseconds since the epoch; empty: the system one.
    // A test moves it between two reads.
    std::function<qint64()> Now;
};

// The backend of the pulls plugin (design.md §5, "Плагин pulls"): for each
// session asks `gh pr view <url> --json ...` for every pull request in its
// `prs` (urls that the adapter takes from the session, sessions.list).
//
// It asks roostd, as the backend of a plugin, for the events `session.*`
// (bus.subscribe), for the sessions (sessions.list: at the start, at each
// poll and when an adapter restarts) and for its own document (store.get at the
// start, store.patch for the result).
//
// The result is published in two ways, with the same value:
//
//   * the document of the plugin: {"pulls": {"<agent>/<session id>":
//   [<pull>]}},
//     a key per session that has a pull request, deleted (a null of the patch)
//     when it has none; the windows read it at their start and follow
//     store.changed;
//   * the event `pulls.changed` {agent, session, pulls}, with `pulls` an empty
//     list when the session has none, for whoever is subscribed.
//
// <pull> is {number, repo, title, state, draft, url, checks, review, status},
// see ParsePull; the list is newest first (the largest number first). A url
// that gh has not answered for is published at once with what its address says
// (number, repo, url), `state` "unknown" and a `status` of "loading" (no look
// ended yet), "error" (gh failed for it) or "nogh" (gh is not on PATH); gh's
// answer replaces it with the full pull and `status` "ok". The document also
// has a top-level `problem` string while gh is missing or not logged in. A
// value is published when it differs from the last one published.
//
// A merged or closed pull request is in the list for Grace after the time
// GitHub says it was merged or closed; a merged one is not asked about again, a
// closed one is, as it may be reopened. A session
// is looked at when it first appears, when its state changes (unless a pull
// request was looked at less than MinAge ago) and at every Interval. The
// answer of `gh` is cached per url, whatever the number of sessions that have
// it, and one url never has two `gh` at once.
//
// `gh` that is not on PATH: no data and one warning for the process. `gh` that
// fails (not logged in, no network, a timeout, an unknown url): the last value
// of the url stays and the failure is one warning for each distinct reason of
// each url, which a later success forgets. Warnings go to stderr with the
// prefix `<4>`, which roostd logs as a warning of the plugin.
class Pulls : public QObject {
    Q_OBJECT

public:
    // Sends one compact JSON-RPC message to roostd.
    using Send = std::function<void(const QByteArray&)>;

    Pulls(PullsOptions options, Send send, QObject* parent = nullptr);
    ~Pulls() override;

    Pulls(const Pulls&) = delete;
    Pulls& operator=(const Pulls&) = delete;

    // Subscribes, reads the document, lists the sessions.
    void Start();

    // One message from roostd. The future yields the response body, or an
    // empty array if none is due.
    QFuture<QByteArray> Handle(QByteArrayView message);

private:
    using SessionKey = std::pair<QString, QString>;  // agent, id
    using Answer = std::function<void(const QJsonObject& response)>;

    struct Tracked {
        QStringList Urls;
    };

    // Why a url has no pull request after a look.
    enum class EFailure { None, Error, NoGh };

    // What is known of a pull request.
    struct Entry {
        std::optional<ParsedPull> Pull;
        EFailure Failure = EFailure::None;
        // Looked at once, with any outcome: Age is since then.
        bool Checked = false;
        bool Queued = false;
        bool Running = false;
        QElapsedTimer Age;
    };

    void SendRequest(const QString& method, const QJsonValue& params,
                     Answer answer);
    void SendNotification(const QString& method, const QJsonValue& params);
    void OnResponse(const QJsonObject& response);
    void OnBusEvent(const QJsonObject& params);
    void ReadDocument();
    void ListSessions(bool refreshAll);
    void OnList(const QJsonObject& result, bool refreshAll);
    // Starts to track a session or notes its urls; true if it is new or its
    // urls changed.
    bool Upsert(const SessionKey& key, const QStringList& urls);
    void Forget(const SessionKey& key);
    // Drops what is cached for urls that no session lists any more.
    void PruneCache();
    // Asks about the urls of the session and publishes what is known.
    void Refresh(const SessionKey& key, std::chrono::milliseconds maxAge);
    void Ensure(const QString& url, std::chrono::milliseconds maxAge);
    void Pump();
    void RunGh(const QString& url);
    void PublishUrl(const QString& url);
    void PublishSession(const SessionKey& key);
    void SetPulls(const SessionKey& key, const QJsonArray& pulls);
    // The line of the document that says why there is nothing to show (empty:
    // nothing is wrong); published when it changes.
    void SetProblem(const QString& problem);
    // Publishes again when the earliest merged or closed pull request that is
    // still in a list at `now` is due to drop out. The same `now` as the list
    // it follows: a read of its own could find the pull request already out,
    // leave no timer, and the list would keep it.
    void ScheduleExpiry(qint64 now);
    // Whether the entry has a pull request that is in lists at `now`.
    bool Shown(const Entry& entry, qint64 now) const;
    qint64 Now() const;
    // One warning for each text of a url, until a `gh` for it succeeds.
    void WarnOnce(const QString& url, const QString& cause);
    void ForgetWarnings(const QString& url);
    void Warn(const QString& message);

    PullsOptions Options_;
    Send Send_;
    jsonrpc::Dispatcher Dispatcher_;
    qint64 NextId_ = 1;
    std::map<qint64, Answer> Pending_;
    QTimer Poll_;
    QTimer Expiry_;
    std::map<SessionKey, Tracked> Sessions_;
    std::map<QString, Entry> Cache_;
    std::deque<QString> Queue_;
    int Running_ = 0;
    // What was last published for each session, and so what the document has.
    std::map<SessionKey, QJsonArray> Published_;
    std::set<std::pair<QString, QString>> Warned_;
    bool GhMissingWarned_ = false;
    QString Problem_;
};

}  // namespace roost::pulls
