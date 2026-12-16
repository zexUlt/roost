// The helper of the PermissionRequest hook of the roost plugin of Claude Code
// (design.md §7, "Диалоги в чате", ADR 016). Claude Code runs it with the
// request as JSON on stdin and waits. It passes the request to roostd, which
// gives it to the chat of that session, and prints what roostd answers: the
// output of the hook that the person chose on a card. It prints nothing and
// exits 0 whenever there is no such answer (no roostd, no chat for the
// session, a closed chat, a dialog answered in the terminal), so the dialog of
// the terminal works as without the plugin.
//
// It talks only to the socket of roostd (ROOST_SOCKET or the default), never
// runs anything from the request and prints only the `hookSpecificOutput`
// object of the answer.

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <unistd.h>

#include <cstdio>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"

namespace {

QString K(const char* text) { return QString::fromLatin1(text); }

// Whether `output` is a decision the adapter could have made for `request`:
// what comes back over the socket is printed to Claude Code, which runs the
// tool on it, so a socket that a stranger listens on must not get a say beyond
// the card. Allow or deny; updatedPermissions only from the suggestions of the
// request; updatedInput the tool input of the request, with nothing but the
// `answers` of a question added.
bool IsDecisionFor(const QJsonObject& request, const QJsonObject& output) {
    if (output.value(K("hookEventName")).toString() != K("PermissionRequest")) {
        return false;
    }
    const QJsonValue value = output.value(K("decision"));
    if (!value.isObject()) {
        return false;
    }
    const QJsonObject decision = value.toObject();
    for (auto it = decision.begin(); it != decision.end(); ++it) {
        if (it.key() != K("behavior") && it.key() != K("message") &&
            it.key() != K("updatedInput") &&
            it.key() != K("updatedPermissions")) {
            return false;
        }
    }
    const QString behavior = decision.value(K("behavior")).toString();
    if (behavior != K("allow") && behavior != K("deny")) {
        return false;
    }
    // A message is the reason of a denial, not of an allow.
    if (behavior == K("allow") && decision.contains(K("message"))) {
        return false;
    }
    if (behavior == K("deny") && (decision.contains(K("updatedInput")) ||
                                  decision.contains(K("updatedPermissions")))) {
        return false;
    }
    if (decision.contains(K("updatedPermissions"))) {
        if (!decision.value(K("updatedPermissions")).isArray()) {
            return false;
        }
        const QJsonArray suggestions =
            request.value(K("permission_suggestions")).toArray();
        for (const QJsonValue& one :
             decision.value(K("updatedPermissions")).toArray()) {
            if (!suggestions.contains(one)) {
                return false;
            }
        }
    }
    if (decision.contains(K("updatedInput"))) {
        if (!decision.value(K("updatedInput")).isObject()) {
            return false;
        }
        QJsonObject given = decision.value(K("updatedInput")).toObject();
        QJsonObject asked = request.value(K("tool_input")).toObject();
        if (request.value(K("tool_name")).toString() == K("AskUserQuestion")) {
            // The answers: strings by exactly the questions that were asked.
            if (given.contains(K("answers"))) {
                if (!given.value(K("answers")).isObject()) {
                    return false;
                }
                QStringList questions;
                for (const QJsonValue& one :
                     asked.value(K("questions")).toArray()) {
                    questions.append(
                        one.toObject().value(K("question")).toString());
                }
                const QJsonObject answers =
                    given.value(K("answers")).toObject();
                if (answers.size() != questions.size()) {
                    return false;
                }
                for (auto it = answers.begin(); it != answers.end(); ++it) {
                    if (!it.value().isString() ||
                        !questions.contains(it.key())) {
                        return false;
                    }
                }
            }
            given.remove(K("answers"));
            asked.remove(K("answers"));
        }
        if (given != asked) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QFile standardInput;
    if (!standardInput.open(stdin, QIODevice::ReadOnly)) {
        return 0;
    }
    const QJsonDocument request =
        QJsonDocument::fromJson(standardInput.readAll());
    if (!request.isObject() ||
        !request.object().value(QStringLiteral("session_id")).isString()) {
        return 0;
    }

    roost::RpcClient client;
    const auto done = [&app](int code) {
        QMetaObject::invokeMethod(
            &app, [&app, code] { app.exit(code); }, Qt::QueuedConnection);
    };
    QFuture<roost::rpc::Result> hello =
        client.Connect(roost::protocol::SocketPath());
    hello.then(&client, [&client, &request, &done](roost::rpc::Result result) {
        // Only the roostd of this user gets the request.
        if (!result || client.PeerUid() != static_cast<qint64>(::geteuid())) {
            done(0);
            return;
        }
        client
            .Request(QStringLiteral("commands.run"),
                     QJsonObject{{QStringLiteral("command"),
                                  QStringLiteral("claude.chat.dialog")},
                                 {QStringLiteral("args"), request.object()}})
            .then(&client, [&done, &request](roost::rpc::Result answer) {
                if (answer && answer->isObject()) {
                    const QJsonValue output = answer->toObject().value(
                        QStringLiteral("hookSpecificOutput"));
                    if (output.isObject() &&
                        IsDecisionFor(request.object(), output.toObject())) {
                        const QByteArray text =
                            QJsonDocument(
                                QJsonObject{
                                    {QStringLiteral("hookSpecificOutput"),
                                     output}})
                                .toJson(QJsonDocument::Compact);
                        std::fwrite(text.constData(), 1,
                                    static_cast<size_t>(text.size()), stdout);
                        std::fflush(stdout);
                    }
                }
                done(0);
            });
    });
    return app.exec();
}
