#include "pulls/backend/pulls.hpp"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>

#include <algorithm>
#include <cstdio>
#include <utility>

#include "pulls/backend/program_run.hpp"
#include "pulls/backend/pull_info.hpp"

namespace roost::pulls {

namespace {

const QString CHANGED_EVENT = QStringLiteral("pulls.changed");

// The reason of an error response, for a warning.
QString ReasonOf(const QJsonObject& response) {
    return response.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("message"))
        .toString();
}

// The key of a session in the document of the plugin.
QString DocumentKey(const std::pair<QString, QString>& key) {
    return key.first + u'/' + key.second;
}

// The first line of the text that has words, trimmed and cut: the reason a
// program failed, in one line.
QString FirstLine(const QByteArray& text) {
    for (const QString& raw : QString::fromUtf8(text).split(u'\n')) {
        const QString line = raw.trimmed();
        if (!line.isEmpty()) {
            return line.left(200);
        }
    }
    return {};
}

}  // namespace

Pulls::Pulls(PullsOptions options, Send send, QObject* parent)
    : QObject(parent), Options_(options), Send_(std::move(send)) {
    Poll_.setInterval(Options_.Interval);
    connect(&Poll_, &QTimer::timeout, this, [this] { ListSessions(true); });
}

Pulls::~Pulls() = default;

void Pulls::Start() {
    // Subscribed before the sessions are asked for: a change between the two
    // is seen as an event, and the later of the two wins.
    SendRequest(
        QStringLiteral("bus.subscribe"),
        QJsonObject{{QStringLiteral("pattern"), QStringLiteral("session.*")}},
        [this](const QJsonObject& response) {
            if (response.contains(QStringLiteral("error"))) {
                Warn(QStringLiteral("cannot subscribe to session.*: %1")
                         .arg(ReasonOf(response)));
            }
            ReadDocument();
        });
    Poll_.start();
}

QFuture<QByteArray> Pulls::Handle(QByteArrayView message) {
    const QJsonDocument parsed = QJsonDocument::fromJson(message.toByteArray());
    if (parsed.isObject()) {
        const QJsonObject object = parsed.object();
        const bool hasId = object.contains(QStringLiteral("id"));
        const QJsonValue method = object.value(QStringLiteral("method"));
        if (!method.isString() && hasId) {
            OnResponse(object);
            return QtFuture::makeReadyValueFuture(QByteArray());
        }
        if (!hasId && method.toString() == QStringLiteral("bus.event")) {
            OnBusEvent(object.value(QStringLiteral("params")).toObject());
            return QtFuture::makeReadyValueFuture(QByteArray());
        }
    }
    return Dispatcher_.Handle(message);
}

void Pulls::SendRequest(const QString& method, const QJsonValue& params,
                        Answer answer) {
    const qint64 id = NextId_++;
    Pending_.emplace(id, std::move(answer));
    Send_(QJsonDocument(QJsonObject{
                            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("id"), id},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), params},
                        })
              .toJson(QJsonDocument::Compact));
}

void Pulls::SendNotification(const QString& method, const QJsonValue& params) {
    Send_(QJsonDocument(QJsonObject{
                            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), params},
                        })
              .toJson(QJsonDocument::Compact));
}

void Pulls::OnResponse(const QJsonObject& response) {
    const auto id = jsonrpc::ToInteger(response.value(QStringLiteral("id")));
    if (!id) {
        return;
    }
    const auto pending = Pending_.find(*id);
    if (pending == Pending_.end()) {
        return;
    }
    const Answer answer = std::move(pending->second);
    Pending_.erase(pending);
    answer(response);
}

void Pulls::OnBusEvent(const QJsonObject& params) {
    const QString name = params.value(QStringLiteral("name")).toString();
    const QJsonObject payload =
        params.value(QStringLiteral("payload")).toObject();
    if (name == QStringLiteral("session.stateChanged")) {
        const SessionKey key{payload.value(QStringLiteral("agent")).toString(),
                             payload.value(QStringLiteral("id")).toString()};
        if (key.second.isEmpty()) {
            return;
        }
        Upsert(key, payload.value(QStringLiteral("cwd")).toString());
        Refresh(key, Options_.MinAge);
    } else if (name == QStringLiteral("session.removed")) {
        Forget({payload.value(QStringLiteral("agent")).toString(),
                payload.value(QStringLiteral("id")).toString()});
    } else if (name == QStringLiteral("session.adapterStarted")) {
        // The adapter does not tell what changed while it was down.
        ListSessions(false);
    }
}

void Pulls::ReadDocument() {
    SendRequest(
        QStringLiteral("store.get"), QJsonObject{},
        [this](const QJsonObject& response) {
            const QJsonValue document = response.value(QStringLiteral("result"))
                                            .toObject()
                                            .value(QStringLiteral("document"));
            if (!document.isObject()) {
                Warn(QStringLiteral("cannot read the document: %1")
                         .arg(ReasonOf(response)));
            }
            // What an earlier run published: kept until the sessions say
            // whether it is still true.
            const QJsonObject kept =
                document.toObject().value(QStringLiteral("pulls")).toObject();
            for (auto it = kept.begin(); it != kept.end(); ++it) {
                const qsizetype slash = it.key().indexOf(u'/');
                if (slash > 0 && it.value().isObject()) {
                    Published_.emplace(SessionKey{it.key().left(slash),
                                                  it.key().mid(slash + 1)},
                                       it.value().toObject());
                }
            }
            ListSessions(true);
        });
}

void Pulls::ListSessions(bool refreshAll) {
    SendRequest(QStringLiteral("sessions.list"), QJsonObject{},
                [this, refreshAll](const QJsonObject& response) {
                    if (response.contains(QStringLiteral("error"))) {
                        Warn(QStringLiteral("cannot list the sessions: %1")
                                 .arg(ReasonOf(response)));
                        return;
                    }
                    OnList(response.value(QStringLiteral("result")).toObject(),
                           refreshAll);
                });
}

void Pulls::OnList(const QJsonObject& result, bool refreshAll) {
    QSet<QString> unavailable;
    for (const QJsonValue& entry :
         result.value(QStringLiteral("unavailable")).toArray()) {
        unavailable.insert(
            entry.toObject().value(QStringLiteral("agent")).toString());
    }
    std::set<SessionKey> listed;
    for (const QJsonValue& entry :
         result.value(QStringLiteral("sessions")).toArray()) {
        const QJsonObject session = entry.toObject();
        const SessionKey key{session.value(QStringLiteral("agent")).toString(),
                             session.value(QStringLiteral("id")).toString()};
        if (key.second.isEmpty()) {
            continue;
        }
        listed.insert(key);
        const bool isNew =
            Upsert(key, session.value(QStringLiteral("cwd")).toString());
        if (refreshAll || isNew) {
            // A poll asks a branch again only when its last look is old enough
            // for the next poll to be due about now: sessions of one branch
            // share one `gh`.
            Refresh(key, refreshAll ? Options_.Interval / 2 : Options_.MinAge);
        }
    }
    // What a listing that answered no longer has is gone; an agent that did
    // not answer says nothing about its sessions.
    std::set<SessionKey> known;
    for (const auto& session : Sessions_) {
        known.insert(session.first);
    }
    for (const auto& published : Published_) {
        known.insert(published.first);
    }
    for (const SessionKey& key : known) {
        if (!listed.contains(key) && !unavailable.contains(key.first)) {
            Forget(key);
        }
    }
}

bool Pulls::Upsert(const SessionKey& key, const QString& cwd) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        Sessions_[key].Cwd = cwd;
        return true;
    }
    if (found->second.Cwd == cwd) {
        return false;
    }
    found->second.Cwd = cwd;
    return true;
}

void Pulls::Forget(const SessionKey& key) {
    Sessions_.erase(key);
    SetPull(key, std::nullopt);
}

void Pulls::Refresh(const SessionKey& key, std::chrono::milliseconds maxAge) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        return;
    }
    Tracked& tracked = found->second;
    if (tracked.Resolving) {
        tracked.AgainMaxAge = tracked.ResolveAgain
                                  ? std::min(tracked.AgainMaxAge, maxAge)
                                  : maxAge;
        tracked.ResolveAgain = true;
        return;
    }
    Resolve(key, maxAge);
}

void Pulls::Resolve(const SessionKey& key, std::chrono::milliseconds maxAge) {
    Tracked& tracked = Sessions_.at(key);
    tracked.Resolving = true;
    const QString cwd = tracked.Cwd;
    const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (!QDir::isAbsolutePath(cwd) || git.isEmpty()) {
        if (git.isEmpty() && !GitMissingWarned_) {
            GitMissingWarned_ = true;
            Warn(
                QStringLiteral("git is not installed or not on PATH: no pull "
                               "requests are shown"));
        }
        Resolved(key, std::nullopt, maxAge);
        return;
    }
    auto* top = new ProgramRun(
        {.Program = git,
         .Args = {QStringLiteral("-C"), cwd, QStringLiteral("rev-parse"),
                  QStringLiteral("--show-toplevel")},
         .WorkingDirectory = {},
         .Timeout = Options_.GitTimeout},
        this);
    top->Start().then(this, [this, key, git, maxAge](const RunResult& found) {
        const QString worktree =
            found && found->ExitCode == 0
                ? QString::fromUtf8(found->StandardOutput).trimmed()
                : QString();
        if (worktree.isEmpty()) {
            Resolved(key, std::nullopt, maxAge);
            return;
        }
        auto* branch = new ProgramRun(
            {.Program = git,
             .Args = {QStringLiteral("-C"), worktree, QStringLiteral("branch"),
                      QStringLiteral("--show-current")},
             .WorkingDirectory = {},
             .Timeout = Options_.GitTimeout},
            this);
        branch->Start().then(this, [this, key, worktree,
                                    maxAge](const RunResult& named) {
            const QString name =
                named && named->ExitCode == 0
                    ? QString::fromUtf8(named->StandardOutput).trimmed()
                    : QString();
            // A detached HEAD has no branch and so no pull request.
            Resolved(key,
                     name.isEmpty()
                         ? std::nullopt
                         : std::optional<TargetKey>(TargetKey{worktree, name}),
                     maxAge);
        });
    });
}

void Pulls::Resolved(const SessionKey& key,
                     const std::optional<TargetKey>& target,
                     std::chrono::milliseconds maxAge) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        return;
    }
    Tracked& tracked = found->second;
    tracked.Resolving = false;
    if (tracked.ResolveAgain) {
        // Asked for again while this ran, perhaps for a new directory.
        tracked.ResolveAgain = false;
        Resolve(key, std::min(maxAge, tracked.AgainMaxAge));
        return;
    }
    const bool moved = tracked.Target != target;
    tracked.Target = target;
    if (!target) {
        SetPull(key, std::nullopt);
        return;
    }
    if (moved) {
        // Not the mark of the branch it left, whatever it takes to ask.
        const auto known = Cache_.find(*target);
        SetPull(key, known != Cache_.end() && known->second.Checked
                         ? known->second.Pull
                         : std::nullopt);
    }
    Ensure(*target, maxAge);
}

void Pulls::Ensure(const TargetKey& target, std::chrono::milliseconds maxAge) {
    Entry& entry = Cache_[target];
    if (entry.Running || entry.Queued) {
        return;
    }
    if (entry.Checked && entry.Age.elapsed() < maxAge.count()) {
        PublishTarget(target);
        return;
    }
    entry.Queued = true;
    Queue_.push_back(target);
    Pump();
}

void Pulls::Pump() {
    while (Running_ < Options_.MaxRunning && !Queue_.empty()) {
        const TargetKey target = Queue_.front();
        Queue_.pop_front();
        RunGh(target);
    }
}

void Pulls::RunGh(const TargetKey& target) {
    Entry& entry = Cache_[target];
    entry.Queued = false;
    const QString gh = QStandardPaths::findExecutable(QStringLiteral("gh"));
    if (gh.isEmpty()) {
        // No data: nothing is shown, whatever was before.
        if (!GhMissingWarned_) {
            GhMissingWarned_ = true;
            Warn(
                QStringLiteral("gh is not installed or not on PATH: no pull "
                               "requests are shown"));
        }
        entry.Pull = std::nullopt;
        entry.Checked = true;
        entry.Age.start();
        PublishTarget(target);
        return;
    }
    GhMissingWarned_ = false;
    entry.Running = true;
    ++Running_;
    auto* run = new ProgramRun(
        {.Program = gh,
         .Args = {QStringLiteral("pr"), QStringLiteral("view"), target.second,
                  QStringLiteral("--json"), GH_FIELDS},
         .WorkingDirectory = target.first,
         .Timeout = Options_.GhTimeout},
        this);
    run->Start().then(this, [this, target](const RunResult& result) {
        Entry& done = Cache_[target];
        done.Running = false;
        --Running_;
        done.Checked = true;
        done.Age.start();
        if (!result) {
            WarnOnce(result.error());
        } else if (result->ExitCode == 0) {
            if (const auto pull =
                    ParsePull(result->StandardOutput, target.second)) {
                done.Pull = pull;
                Warned_.clear();
            } else {
                WarnOnce(
                    QStringLiteral("gh pr view printed something that is "
                                   "no pull request"));
            }
        } else {
            const QString said = QString::fromUtf8(result->StandardError);
            if (SaysNoPull(said)) {
                // gh works, the branch has no pull request.
                done.Pull = std::nullopt;
                Warned_.clear();
            } else {
                const QString reason = FirstLine(result->StandardError);
                WarnOnce(QStringLiteral("gh pr view failed: %1")
                             .arg(reason.isEmpty()
                                      ? QStringLiteral("exit %1").arg(
                                            result->ExitCode)
                                      : reason));
            }
        }
        PublishTarget(target);
        Pump();
    });
}

void Pulls::PublishTarget(const TargetKey& target) {
    const auto found = Cache_.find(target);
    if (found == Cache_.end()) {
        return;
    }
    const std::optional<QJsonObject> pull = found->second.Pull;
    std::vector<SessionKey> keys;
    for (const auto& [key, tracked] : Sessions_) {
        if (tracked.Target == target) {
            keys.push_back(key);
        }
    }
    for (const SessionKey& key : keys) {
        SetPull(key, pull);
    }
}

void Pulls::SetPull(const SessionKey& key,
                    const std::optional<QJsonObject>& pull) {
    const auto published = Published_.find(key);
    if (pull ? (published != Published_.end() && published->second == *pull)
             : published == Published_.end()) {
        return;
    }
    if (pull) {
        Published_.insert_or_assign(key, *pull);
    } else {
        Published_.erase(key);
    }
    const QJsonValue value =
        pull ? QJsonValue(*pull) : QJsonValue(QJsonValue::Null);
    SendRequest(
        QStringLiteral("store.patch"),
        QJsonObject{{QStringLiteral("patch"),
                     QJsonObject{{QStringLiteral("pulls"),
                                  QJsonObject{{DocumentKey(key), value}}}}}},
        [](const QJsonObject& response) {
            if (response.contains(QStringLiteral("error"))) {
                std::fprintf(stderr,
                             "<4>pulls: cannot keep the pull request: %s\n",
                             qUtf8Printable(ReasonOf(response)));
                std::fflush(stderr);
            }
        });
    SendNotification(
        QStringLiteral("bus.publish"),
        QJsonObject{{QStringLiteral("name"), CHANGED_EVENT},
                    {QStringLiteral("payload"),
                     QJsonObject{{QStringLiteral("agent"), key.first},
                                 {QStringLiteral("session"), key.second},
                                 {QStringLiteral("pull"), value}}}});
}

void Pulls::WarnOnce(const QString& cause) {
    if (Warned_.contains(cause)) {
        return;
    }
    Warned_.insert(cause);
    Warn(cause);
}

void Pulls::Warn(const QString& message) {
    const QByteArray line = message.simplified().toUtf8();
    std::fprintf(stderr, "<4>pulls: %s\n", line.constData());
    std::fflush(stderr);
}

}  // namespace roost::pulls
