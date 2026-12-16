// The helper of the PermissionRequest and Stop hooks of the roost plugin of
// Claude Code (design.md §7, "Диалоги в чате", ADR 016). Claude Code runs it
// with the request as JSON on stdin and waits. It passes the request to roostd,
// which gives it to the chat of that session, and prints what roostd answers:
// the output of the hook that the person chose on a card. It prints nothing and
// exits 0 whenever there is no such answer (no roostd, no chat for the
// session, a closed chat, a dialog answered in the terminal), so the dialog of
// the terminal works as without the plugin.
//
// It talks only to the socket of roostd (ROOST_SOCKET or the default), never
// runs anything from the request and prints only the `hookSpecificOutput`
// object of the answer.
//
// On a Stop it sends roostd the context window that Claude Code reports
// (`model`, `context_window.context_window_size`, with `session_id`: nothing
// else of the input), prints nothing, never waits long and always exits 0.

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <unistd.h>

#include <cmath>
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

// The Stop hook: the window of the session for the status line of the chat.
int SendWindow(QCoreApplication& app, const QJsonObject& input) {
    const QJsonValue model = input.value(K("model"));
    const QJsonValue window = input.value(K("context_window"))
                                  .toObject()
                                  .value(K("context_window_size"));
    // Bounded like the backend takes it: strings, an integer in a sane range.
    const double size = window.toDouble();
    if (input.value(K("session_id")).toString().size() > 64 ||
        !model.isString() || model.toString().size() > 128 ||
        !window.isDouble() || size != std::floor(size) || size < 1000 ||
        size > 100'000'000) {
        return 0;
    }
    roost::RpcClient client;
    const auto done = [&app](int code) {
        QMetaObject::invokeMethod(
            &app, [&app, code] { app.exit(code); }, Qt::QueuedConnection);
    };
    // A turn must not wait for roostd.
    QTimer::singleShot(2000, &app, [&done] { done(0); });
    const QJsonObject args{
        {K("session_id"), input.value(K("session_id"))},
        {K("model"), model},
        {K("context_window_size"), static_cast<qint64>(size)}};
    client.Connect(roost::protocol::SocketPath())
        .then(&client, [&client, &done, args](roost::rpc::Result result) {
            if (!result ||
                client.PeerUid() != static_cast<qint64>(::geteuid())) {
                done(0);
                return;
            }
            client
                .Request(K("commands.run"),
                         QJsonObject{{K("command"), K("claude.chat.window")},
                                     {K("args"), args}})
                .then(&client, [&done](roost::rpc::Result) { done(0); });
        });
    return app.exec();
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

    if (request.object().value(QStringLiteral("hook_event_name")).toString() ==
        QStringLiteral("Stop")) {
        return SendWindow(app, request.object());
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
