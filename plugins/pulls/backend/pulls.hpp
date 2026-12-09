#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QFuture>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QSet>
#include <QString>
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

namespace roost::pulls {

namespace jsonrpc = plugin::jsonrpc;

struct PullsOptions {
    // How often every session is looked at again.
    std::chrono::milliseconds Interval{300'000};
    // A change of state of a session looks at its branch again only if the
    // last look is older than this.
    std::chrono::milliseconds MinAge{30'000};
    // A `gh` or `git` that runs longer is killed.
    std::chrono::milliseconds GhTimeout{30'000};
    std::chrono::milliseconds GitTimeout{10'000};
    // `gh` runs at most this many at once, one per branch.
    int MaxRunning = 4;
};

// The backend of the pulls plugin (design.md §5, "Плагин pulls"): for the
// directory of each session finds the git worktree and the branch, and asks
// `gh pr view <branch> --json ...` there for the pull request of the branch.
//
// It asks roostd, as the backend of a plugin, for the events `session.*`
// (bus.subscribe), for the sessions (sessions.list: at the start, at each
// poll and when an adapter restarts) and for its own document (store.get at the
// start, store.patch for the result).
//
// The result is published in two ways, with the same value:
//
//   * the document of the plugin: {"pulls": {"<agent>/<session id>": <pull>}},
//     a key per session that has a pull request, deleted (a null of the patch)
//     when it has none; the windows read it at their start and follow
//     store.changed;
//   * the event `pulls.changed` {agent, session, pull}, with `pull` null when
//     the session has none, for whoever is subscribed.
//
// <pull> is {number, state, url, checks, review, branch}, see ParsePull. A
// value is published when it differs from the last one published.
//
// A session is looked at when it first appears, when its state changes (unless
// its branch was looked at less than MinAge ago) and at every Interval. The
// answer of `gh` is cached per (git worktree, branch), whatever the number of
// sessions in it, and one branch never has two `gh` at once. A directory that
// is no git worktree, a detached HEAD, a branch without a pull request: no
// mark, no message.
//
// `gh` that is not on PATH: no data and one warning for the process. `gh` that
// fails (not logged in, no network, a timeout): the last value of the branch
// stays and the failure is one warning for each distinct reason, which a
// later success forgets. Warnings go to stderr with the prefix `<4>`, which
// roostd logs as a warning of the plugin.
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
    using TargetKey = std::pair<QString, QString>;   // worktree, branch
    using Answer = std::function<void(const QJsonObject& response)>;

    struct Tracked {
        QString Cwd;
        std::optional<TargetKey> Target;
        bool Resolving = false;
        // A look was asked for while one was running.
        bool ResolveAgain = false;
        std::chrono::milliseconds AgainMaxAge{0};
    };

    // What is known of a branch.
    struct Entry {
        std::optional<QJsonObject> Pull;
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
    // Starts to track a session or notes its directory; true if it is new or
    // its directory changed.
    bool Upsert(const SessionKey& key, const QString& cwd);
    void Forget(const SessionKey& key);
    // Finds the worktree and the branch of the session, then the pull request.
    void Refresh(const SessionKey& key, std::chrono::milliseconds maxAge);
    void Resolve(const SessionKey& key, std::chrono::milliseconds maxAge);
    void Resolved(const SessionKey& key, const std::optional<TargetKey>& target,
                  std::chrono::milliseconds maxAge);
    void Ensure(const TargetKey& target, std::chrono::milliseconds maxAge);
    void Pump();
    void RunGh(const TargetKey& target);
    void PublishTarget(const TargetKey& target);
    void SetPull(const SessionKey& key, const std::optional<QJsonObject>& pull);
    // One warning for each text, until a `gh` succeeds.
    void WarnOnce(const QString& cause);
    void Warn(const QString& message);

    PullsOptions Options_;
    Send Send_;
    jsonrpc::Dispatcher Dispatcher_;
    qint64 NextId_ = 1;
    std::map<qint64, Answer> Pending_;
    QTimer Poll_;
    std::map<SessionKey, Tracked> Sessions_;
    std::map<TargetKey, Entry> Cache_;
    std::deque<TargetKey> Queue_;
    int Running_ = 0;
    // What was last published for each session, and so what the document has.
    std::map<SessionKey, QJsonObject> Published_;
    QSet<QString> Warned_;
    bool GhMissingWarned_ = false;
    bool GitMissingWarned_ = false;
};

}  // namespace roost::pulls
