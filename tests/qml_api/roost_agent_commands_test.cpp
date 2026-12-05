// Roost.agentCommandIds(list, verbs): the <agent>.<verb> ids of the agents in
// a plugins.list answer. The answers are real JSON text, parsed as the window
// gets them; the QML cases call the singleton with a JS object, as the panels
// do. No roostd: the call has nothing behind it.

#include <QJsonDocument>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QTest>

#include <memory>

#include "qml_api/agent_commands.hpp"
#include "qml_api/roost_singleton.hpp"

using namespace roost;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

const QStringList VERBS = {"stop", "remove", "respawn"};

QVariantMap Parse(const char* json) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    return error.error == QJsonParseError::NoError
               ? document.object().toVariantMap()
               : QVariantMap{};
}

QStringList Ids(const QVariantList& entries) {
    QStringList ids;
    for (const QVariant& entry : entries) {
        ids.append(entry.toMap().value("id").toString());
    }
    return ids;
}

// Two agents, a plugin with no agents that declares a command of its own, and
// a command that is no agent's.
const char* const LIST = R"({"plugins": [
  {"id": "claude", "contributes": {
    "agents": [{"id": "claude"}],
    "commands": [{"id": "claude.stop"}, {"id": "claude.remove"},
                 {"id": "claude.respawnAll"}]}},
  {"id": "codex", "contributes": {
    "agents": [{"id": "codex"}],
    "commands": [{"id": "codex.respawn"}, {"id": "codex.stop"}]}},
  {"id": "sessions", "contributes": {
    "commands": [{"id": "sessions.newSession"}, {"id": "sessions.stop"}]}}
], "problems": []})";

}  // namespace

class RoostAgentCommandsTest : public QObject {
    Q_OBJECT

private slots:
    void AgentsAndTheirCommands() {
        const QVariantList entries = AgentCommandIds(Parse(LIST), VERBS);
        // Per agent in the order of the list, per verb in the order asked;
        // the verb a plugin does not declare is left out, and so is the
        // command of the plugin that is no agent.
        QCOMPARE(Ids(entries), (QStringList{"claude.stop", "claude.remove",
                                            "codex.stop", "codex.respawn"}));
        const QVariantMap second = entries.at(1).toMap();
        QCOMPARE(second.value("agent").toString(), QString("claude"));
        QCOMPARE(second.value("verb").toString(), QString("remove"));
        QCOMPARE(second.value("id").toString(), QString("claude.remove"));
    }

    void VerbsDecideTheSet() {
        QCOMPARE(Ids(AgentCommandIds(Parse(LIST), {"respawnAll"})),
                 (QStringList{"claude.respawnAll"}));
        QVERIFY(AgentCommandIds(Parse(LIST), {}).isEmpty());
    }

    void PluginWithoutAgents() {
        const QVariantMap list = Parse(R"({"plugins": [
          {"id": "sessions", "contributes": {
            "commands": [{"id": "sessions.stop"}]}},
          {"id": "empty"}]})");
        QVERIFY(AgentCommandIds(list, VERBS).isEmpty());
    }

    void AgentOfOnePluginCommandOfAnother() {
        const QVariantMap list = Parse(R"({"plugins": [
          {"id": "a", "contributes": {"agents": [{"id": "x"}]}},
          {"id": "b", "contributes": {"commands": [{"id": "x.stop"}]}}]})");
        QCOMPARE(Ids(AgentCommandIds(list, VERBS)), (QStringList{"x.stop"}));
    }

    void AnIdComesOnce() {
        const QVariantMap list = Parse(R"({"plugins": [
          {"id": "a", "contributes": {"agents": [{"id": "x"}, {"id": "x"}],
            "commands": [{"id": "x.stop"}, {"id": "x.stop"}]}}]})");
        QCOMPARE(Ids(AgentCommandIds(list, VERBS)), (QStringList{"x.stop"}));
    }

    void MalformedEntriesAreSkipped() {
        // Each broken entry sits next to a good agent; the good one is read.
        const QVariantMap list = Parse(R"({"plugins": [
          "text", 7, null, {"id": "no-contributes"},
          {"id": "b1", "contributes": "text"},
          {"id": "b2", "contributes": {"agents": {"id": "z"},
                                        "commands": "z.stop"}},
          {"id": "b3", "contributes": {
            "agents": [{"id": 5}, {"id": ""}, {}, "text", null, {"id": "z"}],
            "commands": [{"id": 5}, {}, "text", null, {"id": "z.stop"},
                         {"id": ".stop"}]}}]})");
        QCOMPARE(Ids(AgentCommandIds(list, VERBS)), (QStringList{"z.stop"}));
    }

    void NoPluginsKey() {
        QVERIFY(AgentCommandIds({}, VERBS).isEmpty());
        QVERIFY(AgentCommandIds(Parse(R"({"plugins": 3})"), VERBS).isEmpty());
    }

    void ThroughQml() {
        // What a panel does: a JS object and a JS array go in, plain objects
        // come out.
        QQmlEngine engine;
        QVERIFY(engine.singletonInstance<RoostSingleton*>("Roost.Api",
                                                          "Roost") != nullptr);
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQml
import Roost.Api

QtObject {
    property var got: Roost.agentCommandIds({
        plugins: [
            {id: "claude", contributes: {agents: [{id: "claude"}],
                commands: [{id: "claude.stop"}, {id: "claude.respawn"}]}},
            {id: "sessions", contributes: {commands: [{id: "sessions.stop"}]}}
        ]
    }, ["stop", "remove", "respawn"])
}
)",
                          QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        const std::unique_ptr<QObject> object(component.create());
        QVERIFY(object != nullptr);
        const QVariantList got = object->property("got").toList();
        QCOMPARE(got.size(), 2);
        QCOMPARE(got.at(0).toMap().value("agent").toString(),
                 QString("claude"));
        QCOMPARE(got.at(0).toMap().value("verb").toString(), QString("stop"));
        QCOMPARE(got.at(1).toMap().value("id").toString(),
                 QString("claude.respawn"));
    }
};

QTEST_MAIN(RoostAgentCommandsTest)
#include "roost_agent_commands_test.moc"
