#include "pulls/backend/pulls.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
#include <cstdio>
#include <limits>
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

// The https urls of `prs` of a session, as roostd serves it.
QStringList UrlsOf(const QJsonObject& session) {
    QStringList urls;
    for (const QJsonValue& url :
         session.value(QStringLiteral("prs")).toArray()) {
        if (url.isString() && url.toString().startsWith(u"https://") &&
            !urls.contains(url.toString())) {
            urls.append(url.toString());
        }
    }
    return urls;
}

// owner/name and the number of https://host/owner/name/pull/N.
struct UrlParts {
    QString Repo;
    int Number = 0;
};

std::optional<UrlParts> PartsOf(const QString& url) {
    static const QRegularExpression PATTERN(
        QStringLiteral("^https://[^/]+/([^/]+/[^/]+)/pull/(\\d+)"));
    const QRegularExpressionMatch match = PATTERN.match(url);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return UrlParts{.Repo = match.captured(1),
                    .Number = match.captured(2).toInt()};
}

const QString PROBLEM_NO_GH =
    QStringLiteral("gh is not installed or not on PATH");
const QString PROBLEM_NO_LOGIN =
    QStringLiteral("gh is not logged in: run gh auth login");

}  // namespace

Pulls::Pulls(PullsOptions options, Send send, QObject* parent)
    : QObject(parent), Options_(options), Send_(std::move(send)) {
    Poll_.setInterval(Options_.Interval);
    connect(&Poll_, &QTimer::timeout, this, [this] { ListSessions(true); });
    Expiry_.setSingleShot(true);
    connect(&Expiry_, &QTimer::timeout, this, [this] {
        std::vector<SessionKey> keys;
        for (const auto& [key, tracked] : Sessions_) {
            keys.push_back(key);
        }
        for (const SessionKey& key : keys) {
            PublishSession(key);
        }
    });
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
        Upsert(key, UrlsOf(payload));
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
            Problem_ =
                document.toObject().value(QStringLiteral("problem")).toString();
            // What an earlier run published: kept until the sessions say
            // whether it is still true.
            const QJsonObject kept =
                document.toObject().value(QStringLiteral("pulls")).toObject();
            for (auto it = kept.begin(); it != kept.end(); ++it) {
                const qsizetype slash = it.key().indexOf(u'/');
                if (slash > 0 && !it.value().isNull()) {
                    // A value of the older shape, a single object, is kept as
                    // a list so that it is replaced or deleted.
                    Published_.emplace(SessionKey{it.key().left(slash),
                                                  it.key().mid(slash + 1)},
                                       it.value().isArray()
                                           ? it.value().toArray()
                                           : QJsonArray{it.value()});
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
        const bool isNew = Upsert(key, UrlsOf(session));
        if (refreshAll || isNew) {
            // A poll asks a pull request again only when its last look is old
            // enough for the next poll to be due about now: sessions with one
            // pull request share one `gh`.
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

bool Pulls::Upsert(const SessionKey& key, const QStringList& urls) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        Sessions_[key].Urls = urls;
        return true;
    }
    if (found->second.Urls == urls) {
        return false;
    }
    found->second.Urls = urls;
    PruneCache();
    return true;
}

void Pulls::PruneCache() {
    std::set<QString> listed;
    for (const auto& [key, tracked] : Sessions_) {
        listed.insert(tracked.Urls.begin(), tracked.Urls.end());
    }
    // A url that is asked about now is left to finish.
    std::erase_if(Cache_, [&](const auto& cached) {
        const auto& [url, entry] = cached;
        if (listed.contains(url) || entry.Running || entry.Queued) {
            return false;
        }
        ForgetWarnings(url);
        return true;
    });
}

void Pulls::Forget(const SessionKey& key) {
    Sessions_.erase(key);
    PruneCache();
    SetPulls(key, {});
}

void Pulls::Refresh(const SessionKey& key, std::chrono::milliseconds maxAge) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        return;
    }
    // A copy: Ensure may publish, which may change nothing here, but the loop
    // does not rely on it.
    const QStringList urls = found->second.Urls;
    // Not the pull requests the session no longer has, whatever it takes to
    // ask for the others.
    PublishSession(key);
    for (const QString& url : urls) {
        Ensure(url, maxAge);
    }
}

void Pulls::Ensure(const QString& url, std::chrono::milliseconds maxAge) {
    Entry& entry = Cache_[url];
    if (entry.Running || entry.Queued) {
        return;
    }
    // A merged pull request is not asked about again; a closed one may be
    // reopened.
    const bool merged =
        entry.Pull &&
        entry.Pull->Pull.value(QStringLiteral("state")).toString() ==
            QStringLiteral("merged");
    // A closed one that is not shown any more is looked at on the interval
    // only, not on every event of a session.
    if (entry.Pull && entry.Pull->EndedAt > 0 && !Shown(entry, Now())) {
        maxAge = std::max(maxAge, Options_.Interval);
    }
    if (entry.Checked && (merged || entry.Age.elapsed() < maxAge.count())) {
        PublishUrl(url);
        return;
    }
    entry.Queued = true;
    Queue_.push_back(url);
    Pump();
}

void Pulls::Pump() {
    while (Running_ < Options_.MaxRunning && !Queue_.empty()) {
        const QString url = Queue_.front();
        Queue_.pop_front();
        RunGh(url);
    }
}

void Pulls::RunGh(const QString& url) {
    Entry& entry = Cache_[url];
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
        entry.Failure = EFailure::NoGh;
        SetProblem(PROBLEM_NO_GH);
        entry.Checked = true;
        entry.Age.start();
        PublishUrl(url);
        return;
    }
    GhMissingWarned_ = false;
    if (Problem_ == PROBLEM_NO_GH) {
        SetProblem({});
    }
    entry.Running = true;
    ++Running_;
    auto* run =
        new ProgramRun({.Program = gh,
                        .Args = {QStringLiteral("pr"), QStringLiteral("view"),
                                 url, QStringLiteral("--json"), GH_FIELDS},
                        .WorkingDirectory = {},
                        .Timeout = Options_.GhTimeout},
                       this);
    run->Start().then(this, [this, url](const RunResult& result) {
        Entry& done = Cache_[url];
        done.Running = false;
        --Running_;
        done.Checked = true;
        done.Age.start();
        done.Failure = EFailure::Error;
        if (!result) {
            WarnOnce(url, result.error());
        } else if (result->ExitCode == 0) {
            if (auto pull = ParsePull(result->StandardOutput)) {
                done.Pull = std::move(pull);
                done.Failure = EFailure::None;
                ForgetWarnings(url);
                SetProblem({});
            } else {
                WarnOnce(url,
                         QStringLiteral("gh pr view printed something that is "
                                        "no pull request"));
            }
        } else {
            const QString reason = FirstLine(result->StandardError);
            if (result->StandardError.contains("gh auth login")) {
                SetProblem(PROBLEM_NO_LOGIN);
            }
            WarnOnce(url,
                     QStringLiteral("gh pr view failed: %1")
                         .arg(reason.isEmpty() ? QStringLiteral("exit %1").arg(
                                                     result->ExitCode)
                                               : reason));
        }
        PublishUrl(url);
        Pump();
    });
}

qint64 Pulls::Now() const {
    return Options_.Now ? Options_.Now() : QDateTime::currentMSecsSinceEpoch();
}

bool Pulls::Shown(const Entry& entry, qint64 now) const {
    if (!entry.Pull) {
        return false;
    }
    return entry.Pull->EndedAt == 0 ||
           now - entry.Pull->EndedAt < Options_.Grace.count();
}

void Pulls::PublishUrl(const QString& url) {
    std::vector<SessionKey> keys;
    for (const auto& [key, tracked] : Sessions_) {
        if (tracked.Urls.contains(url)) {
            keys.push_back(key);
        }
    }
    for (const SessionKey& key : keys) {
        PublishSession(key);
    }
}

void Pulls::PublishSession(const SessionKey& key) {
    const auto found = Sessions_.find(key);
    if (found == Sessions_.end()) {
        return;
    }
    const qint64 now = Now();
    std::vector<QJsonObject> shown;
    for (const QString& url : found->second.Urls) {
        const auto parts = PartsOf(url);
        const QString repo = parts ? parts->Repo : QString();
        const auto cached = Cache_.find(url);
        const Entry* entry = cached == Cache_.end() ? nullptr : &cached->second;
        if (entry != nullptr && entry->Pull) {
            // Dropped out after its grace: not in the list at all.
            if (Shown(*entry, now)) {
                QJsonObject pull = entry->Pull->Pull;
                pull.insert(QStringLiteral("repo"), repo);
                pull.insert(QStringLiteral("status"), QStringLiteral("ok"));
                shown.push_back(pull);
            }
        } else if (parts) {
            QString status = QStringLiteral("loading");
            if (entry != nullptr && entry->Checked) {
                status = entry->Failure == EFailure::NoGh
                             ? QStringLiteral("nogh")
                             : QStringLiteral("error");
            }
            shown.push_back(
                {{QStringLiteral("number"), parts->Number},
                 {QStringLiteral("repo"), repo},
                 {QStringLiteral("title"), QString()},
                 {QStringLiteral("state"), QStringLiteral("unknown")},
                 {QStringLiteral("draft"), false},
                 {QStringLiteral("url"), url},
                 {QStringLiteral("checks"), QStringLiteral("none")},
                 {QStringLiteral("review"), QString()},
                 {QStringLiteral("status"), status}});
        }
    }
    std::ranges::sort(shown, [](const QJsonObject& a, const QJsonObject& b) {
        return a.value(QStringLiteral("number")).toInt() >
               b.value(QStringLiteral("number")).toInt();
    });
    QJsonArray list;
    for (const QJsonObject& pull : shown) {
        list.append(pull);
    }
    SetPulls(key, list);
    ScheduleExpiry(now);
}

void Pulls::ScheduleExpiry(qint64 now) {
    qint64 soonest = -1;
    for (const auto& [url, entry] : Cache_) {
        if (Shown(entry, now) && entry.Pull->EndedAt > 0) {
            const qint64 left =
                entry.Pull->EndedAt + Options_.Grace.count() - now;
            soonest = soonest < 0 ? left : std::min(soonest, left);
        }
    }
    if (soonest >= 0) {
        // QTimer takes an int of milliseconds: a longer grace would wrap.
        Expiry_.start(static_cast<int>(
            std::min<qint64>(std::max<qint64>(soonest, 0) + 1,
                             std::numeric_limits<int>::max())));
    }
}

void Pulls::SetPulls(const SessionKey& key, const QJsonArray& pulls) {
    const auto published = Published_.find(key);
    if (pulls.isEmpty()
            ? published == Published_.end()
            : (published != Published_.end() && published->second == pulls)) {
        return;
    }
    if (pulls.isEmpty()) {
        Published_.erase(key);
    } else {
        Published_.insert_or_assign(key, pulls);
    }
    const QJsonValue value =
        pulls.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(pulls);
    SendRequest(
        QStringLiteral("store.patch"),
        QJsonObject{{QStringLiteral("patch"),
                     QJsonObject{{QStringLiteral("pulls"),
                                  QJsonObject{{DocumentKey(key), value}}}}}},
        [](const QJsonObject& response) {
            if (response.contains(QStringLiteral("error"))) {
                std::fprintf(stderr,
                             "<4>pulls: cannot keep the pull requests: %s\n",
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
                                 {QStringLiteral("pulls"), pulls}}}});
}

void Pulls::SetProblem(const QString& problem) {
    if (problem == Problem_) {
        return;
    }
    Problem_ = problem;
    SendRequest(QStringLiteral("store.patch"),
                QJsonObject{{QStringLiteral("patch"),
                             QJsonObject{{QStringLiteral("problem"),
                                          problem.isEmpty()
                                              ? QJsonValue(QJsonValue::Null)
                                              : QJsonValue(problem)}}}},
                [](const QJsonObject&) {});
}

void Pulls::WarnOnce(const QString& url, const QString& cause) {
    if (Warned_.contains({url, cause})) {
        return;
    }
    Warned_.insert({url, cause});
    Warn(cause);
}

void Pulls::ForgetWarnings(const QString& url) {
    std::erase_if(Warned_,
                  [&url](const auto& warned) { return warned.first == url; });
}

void Pulls::Warn(const QString& message) {
    const QByteArray line = message.simplified().toUtf8();
    std::fprintf(stderr, "<4>pulls: %s\n", line.constData());
    std::fflush(stderr);
}

}  // namespace roost::pulls
