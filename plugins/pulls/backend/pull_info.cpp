#include "pulls/backend/pull_info.hpp"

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

std::optional<QJsonObject> ParsePull(const QByteArray& json,
                                     const QString& branch) {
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
    return QJsonObject{
        {QStringLiteral("number"), number},
        {QStringLiteral("state"),
         object.value(QStringLiteral("state")).toString().toLower()},
        {QStringLiteral("url"), url},
        {QStringLiteral("checks"),
         ChecksOf(object.value(QStringLiteral("statusCheckRollup")).toArray())},
        {QStringLiteral("review"),
         object.value(QStringLiteral("reviewDecision")).toString().toLower()},
        {QStringLiteral("branch"), branch},
    };
}

bool SaysNoPull(const QString& standardError) {
    return standardError.contains(QStringLiteral("no pull requests found"),
                                  Qt::CaseInsensitive);
}

}  // namespace roost::pulls
