#include "qml_api/agent_commands.hpp"

#include <QSet>
#include <QString>
#include <QVariant>

namespace roost {

namespace {

// The ids of the objects of `contributes.<key>` of every plugin, in order.
QStringList idsOf(const QVariantList& plugins, const QString& key) {
    QStringList ids;
    for (const QVariant& plugin : plugins) {
        const QVariantMap contributes =
            plugin.toMap().value(QStringLiteral("contributes")).toMap();
        for (const QVariant& entry : contributes.value(key).toList()) {
            const QVariant id = entry.toMap().value(QStringLiteral("id"));
            if (id.metaType().id() == QMetaType::QString &&
                !id.toString().isEmpty()) {
                ids.append(id.toString());
            }
        }
    }
    return ids;
}

}  // namespace

QVariantList AgentCommandIds(const QVariantMap& list,
                             const QStringList& verbs) {
    const QVariantList plugins = list.value(QStringLiteral("plugins")).toList();
    const QStringList commandList = idsOf(plugins, QStringLiteral("commands"));
    const QSet<QString> commands(commandList.begin(), commandList.end());
    QSet<QString> seen;
    QVariantList result;
    for (const QString& agent : idsOf(plugins, QStringLiteral("agents"))) {
        for (const QString& verb : verbs) {
            const QString id = agent + QLatin1Char('.') + verb;
            if (commands.contains(id) && !seen.contains(id)) {
                seen.insert(id);
                result.append(QVariantMap{{QStringLiteral("agent"), agent},
                                          {QStringLiteral("verb"), verb},
                                          {QStringLiteral("id"), id}});
            }
        }
    }
    return result;
}

}  // namespace roost
