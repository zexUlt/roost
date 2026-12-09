#include "pulls/backend/pull_info.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

namespace roost::pulls {

namespace {

QString ChecksOf(const QJsonArray& rollup) {
    if (rollup.isEmpty()) {
        return QStringLiteral("none");
    }
    static const QSet<QString> FAILED{
        QStringLiteral("FAILURE"),         QStringLiteral("TIMED_OUT"),
        QStringLiteral("CANCELLED"),       QStringLiteral("ACTION_REQUIRED"),
        QStringLiteral("STARTUP_FAILURE"), QStringLiteral("ERROR")};
    static const QSet<QString> FINISHED{
        QStringLiteral("SUCCESS"), QStringLiteral("NEUTRAL"),
        QStringLiteral("SKIPPED"), QStringLiteral("STALE")};
    bool pending = false;
    for (const QJsonValue& entry : rollup) {
        const QJsonObject check = entry.toObject();
        // A check run has `status` and `conclusion`, a status context only
        // `state`.
        QString verdict = check.value(QStringLiteral("conclusion")).toString();
        if (verdict.isEmpty()) {
            verdict = check.value(QStringLiteral("state")).toString();
        }
        if (FAILED.contains(verdict)) {
            return QStringLiteral("failing");
        }
        if (!FINISHED.contains(verdict)) {
            pending = true;
        }
    }
    return pending ? QStringLiteral("pending") : QStringLiteral("passing");
}

}  // namespace

std::optional<ParsedPull> ParsePull(const QByteArray& json) {
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject object = document.object();
    const int number = object.value(QStringLiteral("number")).toInt();
    const QString url = object.value(QStringLiteral("url")).toString();
    if (number <= 0 || url.isEmpty()) {
        return std::nullopt;
    }
    ParsedPull parsed;
    const QString state =
        object.value(QStringLiteral("state")).toString().toLower();
    parsed.Pull = QJsonObject{
        {QStringLiteral("number"), number},
        {QStringLiteral("title"),
         object.value(QStringLiteral("title")).toString()},
        {QStringLiteral("state"), state},
        {QStringLiteral("draft"),
         object.value(QStringLiteral("isDraft")).toBool()},
        {QStringLiteral("url"), url},
        {QStringLiteral("checks"),
         ChecksOf(object.value(QStringLiteral("statusCheckRollup")).toArray())},
        {QStringLiteral("review"),
         object.value(QStringLiteral("reviewDecision")).toString().toLower()},
    };
    if (state == QStringLiteral("merged") ||
        state == QStringLiteral("closed")) {
        const QString key = state == QStringLiteral("merged")
                                ? QStringLiteral("mergedAt")
                                : QStringLiteral("closedAt");
        const QDateTime ended =
            QDateTime::fromString(object.value(key).toString(), Qt::ISODate);
        parsed.EndedAt = ended.isValid() ? ended.toMSecsSinceEpoch()
                                         : QDateTime::currentMSecsSinceEpoch();
    }
    return parsed;
}

}  // namespace roost::pulls
