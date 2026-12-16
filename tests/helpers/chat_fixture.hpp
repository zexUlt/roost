#pragma once

// The agent of the chat tests: a plugin whose backend is fixture_backend
// (FIXTURE_BACKEND_PATH, which the test defines). It answers
// <agent>.chat.<verb> from chat.json, records every call in chat.calls (both in
// the plugin's directory), and the events <agent>.chat.* are published through
// its command fixture.notify (bus.publish). Shared by the panel test and the
// settings window test.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QTest>

#include <utility>

#include "api/api.hpp"

namespace roost::testing {

inline constexpr int PUBLISH_TIMEOUT_MS = 10000;

// The plugin `agent` in `directory`: the fixture backend, the chat commands
// (internal, as the real ones), the sessions `ids` it lists. `chat` false: no
// chat commands and no capability chat, only the sessions. The commands
// fixture.* are those of the agents fixchat and claude.
inline bool WriteChatAgent(const QString& directory, const QString& agent,
                           const QStringList& ids, bool chat = true) {
    QDir dir(directory);
    if (!dir.mkpath(".") || !QFile::link(QStringLiteral(FIXTURE_BACKEND_PATH),
                                         dir.filePath("backend"))) {
        return false;
    }
    QJsonArray commands;
    if (agent == "fixchat" || agent == "claude") {
        commands = {
            QJsonObject{{"id", "fixture.notify"}, {"title", "fixture.notify"}},
            QJsonObject{{"id", "fixture.echo"}, {"title", "fixture.echo"}},
            QJsonObject{{"id", "fixture.crash"}, {"title", "fixture.crash"}}};
    }
    for (const char* verb :
         {"open", "close", "history", "send", "interrupt", "setup", "runtime",
          "dialogPlugin", "answer", "columns", "commands"}) {
        if (!chat) {
            break;
        }
        const QString id = agent + ".chat." + verb;
        commands.append(
            QJsonObject{{"id", id}, {"title", id}, {"internal", true}});
    }
    const QJsonObject manifest{
        {"id", agent},
        {"version", "1"},
        {"api", "0"},
        {"backend", QJsonObject{{"command", QJsonArray{"backend"}}}},
        {"contributes",
         QJsonObject{
             {"commands", commands},
             {"agents",
              QJsonArray{QJsonObject{
                  {"id", agent},
                  {"capabilities", chat ? QJsonArray{"chat", "nativeTuiAttach"}
                                        : QJsonArray{"nativeTuiAttach"}}}}}}}};
    QJsonArray sessions;
    for (const QString& id : ids) {
        sessions.append(QJsonObject{{"id", id},
                                    {"state", "idle"},
                                    {"title", "Chat " + id},
                                    {"cwd", "/"}});
    }
    const QJsonObject listing{
        {"agent.listSessions",
         QJsonObject{{agent, QJsonObject{{"result", sessions}}}}}};
    for (const auto& [name, json] :
         {std::pair{QString("plugin.json"), manifest},
          std::pair{QString("agent.json"), listing}}) {
        QSaveFile file(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) ||
            file.write(QJsonDocument(json).toJson()) < 0 || !file.commit()) {
            return false;
        }
    }
    return true;
}

// What the backend in `directory` answers to the chat commands from now on.
inline bool WriteChatAnswers(const QString& directory,
                             const QJsonObject& answers) {
    QSaveFile file(directory + "/chat.json");
    return file.open(QIODevice::WriteOnly) &&
           file.write(QJsonDocument(answers).toJson()) >= 0 && file.commit();
}

// The calls the backend in `directory` has had, {verb, args}, oldest first,
// those of `verb` when it is given.
inline QList<QJsonObject> ChatCalls(const QString& directory,
                                    const QString& verb = {}) {
    QFile file(directory + "/chat.calls");
    QList<QJsonObject> calls;
    if (!file.open(QIODevice::ReadOnly)) {
        return calls;
    }
    for (const QByteArray& line : file.readAll().split('\n')) {
        const QJsonObject call = QJsonDocument::fromJson(line).object();
        if (!call.isEmpty() &&
            (verb.isEmpty() || call.value("verb").toString() == verb)) {
            calls.append(call);
        }
    }
    return calls;
}

// The backend of a plugin with fixture.notify publishes `name` (the whole
// name, `claude.chat.runtime`). True when the command has answered.
inline bool PublishFromBackend(api::Api& api, const QString& name,
                               const QJsonObject& payload) {
    // A notification of the backend, without an id.
    const QJsonObject message{
        {"jsonrpc", "2.0"},
        {"method", "bus.publish"},
        {"params", QJsonObject{{"name", name}, {"payload", payload}}}};
    const QFuture<rpc::Result> run =
        api.Commands().Run("fixture.notify", QJsonArray{message});
    return QTest::qWaitFor([&] { return run.isFinished(); },
                           PUBLISH_TIMEOUT_MS) &&
           run.result().has_value();
}

}  // namespace roost::testing
