#pragma once

#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

namespace roost {

// The session commands of the agents in a plugins.list answer: for each
// agent in `contributes.agents` and each of `verbs`, the entry
// {agent, verb, id} with id "<agent>.<verb>", when some plugin declares that
// id in `contributes.commands`. The order is that of the list (agents), then
// that of `verbs`; an id comes once. A command of a plugin that is no agent
// (`sessions.newSession`) is no agent's command. An entry that has not the
// shape (a plugin, `contributes`, an agent or a command that is no object, an
// id that is no non-empty string) is skipped, the rest is read. `list` is the
// answer of Roost.call("plugins.list"): {plugins, problems}.
QVariantList AgentCommandIds(const QVariantMap& list, const QStringList& verbs);

}  // namespace roost
