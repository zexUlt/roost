#include "claude/backend/agents.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSet>

#include <optional>

#include "common/json_rpc.hpp"

namespace roost::claude {

namespace {

QString StateOf(const QJsonObject& entry, const QString& id,
                QStringList& warnings) {
    const QString state = entry.value(QStringLiteral("state")).toString();
    const QString status = entry.value(QStringLiteral("status")).toString();
    if (state == QStringLiteral("working")) {
        // Esc on a question leaves `working` at an empty prompt until the next
        // turn; a background subagent keeps `status: busy`, not `idle`.
        return status == QStringLiteral("idle") ? QStringLiteral("idle")
                                                : state;
    }
    if (state == QStringLiteral("blocked") || state == QStringLiteral("idle") ||
        state == QStringLiteral("failed")) {
        return state;
    }
    if (state == QStringLiteral("needs_input")) {
        return QStringLiteral("blocked");
    }
    if (state == QStringLiteral("done")) {
        // A finished session that took a new turn.
        return status == QStringLiteral("busy") ? QStringLiteral("working")
                                                : state;
    }
    warnings.append(
        QStringLiteral("session %1 is in state \"%2\"; it is taken as idle")
            .arg(id, state));
    return QStringLiteral("idle");
}

}  // namespace

QJsonObject ToJson(const Session& session) {
    QJsonObject json{
        {QStringLiteral("id"), session.Id},
        {QStringLiteral("state"), session.State},
        {QStringLiteral("title"), session.Title},
        {QStringLiteral("cwd"), session.WorkingDirectory},
    };
    if (session.StartedAt > 0) {
        json.insert(QStringLiteral("startedAt"), session.StartedAt);
    }
    if (session.ActiveAt > 0) {
        json.insert(QStringLiteral("activeAt"), session.ActiveAt);
    }
    if (session.Ended) {
        json.insert(QStringLiteral("ended"), true);
    }
    if (!session.Detail.isEmpty()) {
        json.insert(QStringLiteral("detail"), session.Detail);
    }
    if (!session.Prs.isEmpty()) {
        json.insert(QStringLiteral("prs"),
                    QJsonArray::fromStringList(session.Prs));
    }
    return json;
}

std::optional<JobState> ReadJobState(const QString& jobsDir,
                                     const QString& id) {
    if (jobsDir.isEmpty() || id.isEmpty() || id.contains(u'/') ||
        id.startsWith(u'.')) {
        return JobState{};
    }
    QFile file(jobsDir + u'/' + id + QStringLiteral("/state.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) {
        return std::nullopt;
    }
    JobState state;
    state.ResumeSessionId =
        document.object().value(QStringLiteral("resumeSessionId")).toString();
    for (const QJsonValue& child :
         document.object().value(QStringLiteral("children")).toArray()) {
        const QJsonObject object = child.toObject();
        const QString href = object.value(QStringLiteral("href")).toString();
        if (object.value(QStringLiteral("kind")).toString() ==
                QStringLiteral("pr") &&
            href.startsWith(QStringLiteral("https://")) &&
            !state.Prs.contains(href)) {
            state.Prs.append(href);
        }
    }
    return state;
}

QString ReadDetail(const QString& jobsDir, const QString& id,
                   const QString& state, QString& problem) {
    problem.clear();
    if (id.isEmpty() || id.contains(u'/') || id.startsWith(u'.')) {
        problem = QStringLiteral("the id is no directory name");
        return {};
    }
    QFile file(jobsDir + u'/' + id + QStringLiteral("/state.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        problem = QStringLiteral("cannot read %1: %2")
                      .arg(file.fileName(), file.errorString());
        return {};
    }
    QJsonParseError error;
    const QJsonDocument document =
        QJsonDocument::fromJson(file.readAll(), &error);
    if (!document.isObject()) {
        problem =
            QStringLiteral("%1 is not a JSON object").arg(file.fileName());
        return {};
    }
    const QJsonObject object = document.object();
    QString detail =
        object.value(QStringLiteral("detail")).toString().trimmed();
    if (detail.isEmpty() && state == QStringLiteral("done")) {
        detail = object.value(QStringLiteral("output"))
                     .toObject()
                     .value(QStringLiteral("result"))
                     .toString()
                     .trimmed();
    }
    if (detail.isEmpty()) {
        problem = QStringLiteral("%1 has no detail").arg(file.fileName());
    }
    return detail;
}

std::expected<Listing, QString> ParseAgents(QByteArrayView output) {
    const QJsonDocument document =
        QJsonDocument::fromJson(output.toByteArray());
    if (!document.isArray()) {
        return std::unexpected(
            QStringLiteral("claude agents printed no JSON array"));
    }
    Listing listing;
    QSet<QString> seen;
    for (const QJsonValue& value : document.array()) {
        const QJsonObject entry = value.toObject();
        if (entry.value(QStringLiteral("kind")).toString() !=
            QStringLiteral("background")) {
            continue;
        }
        const QJsonValue id = entry.value(QStringLiteral("id"));
        if (!id.isString() || id.toString().isEmpty()) {
            listing.Warnings.append(
                QStringLiteral("a background session has no id; it is left "
                               "out"));
            continue;
        }
        Session session;
        session.Id = id.toString();
        if (seen.contains(session.Id)) {
            listing.Warnings.append(
                QStringLiteral("session %1 is listed twice; the first one is "
                               "kept")
                    .arg(session.Id));
            continue;
        }
        seen.insert(session.Id);
        session.State = StateOf(entry, session.Id, listing.Warnings);
        const QString name = entry.value(QStringLiteral("name")).toString();
        session.Title = name.isEmpty() ? session.Id : name;
        session.WorkingDirectory =
            entry.value(QStringLiteral("cwd")).toString();
        session.TranscriptId =
            entry.value(QStringLiteral("sessionId")).toString();
        session.Status = entry.value(QStringLiteral("status")).toString();
        const QJsonValue waiting = entry.value(QStringLiteral("waitingFor"));
        session.WaitingFor =
            waiting.isString()
                ? waiting.toString()
                : (waiting.isObject()
                       ? QString::fromUtf8(QJsonDocument(waiting.toObject())
                                               .toJson(QJsonDocument::Compact))
                       : QString());
        const std::optional<qint64> startedAt = plugin::jsonrpc::ToInteger(
            entry.value(QStringLiteral("startedAt")));
        session.StartedAt = startedAt.value_or(0) > 0 ? *startedAt : 0;
        session.ActiveAt = session.StartedAt;
        session.Ended = !entry.contains(QStringLiteral("pid"));
        listing.Sessions.push_back(session);
    }
    return listing;
}

}  // namespace roost::claude
