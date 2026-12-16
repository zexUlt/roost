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
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"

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
        if (!result) {
            done(0);
            return;
        }
        client
            .Request(QStringLiteral("commands.run"),
                     QJsonObject{{QStringLiteral("command"),
                                  QStringLiteral("claude.chat.dialog")},
                                 {QStringLiteral("args"), request.object()}})
            .then(&client, [&done](roost::rpc::Result answer) {
                if (answer && answer->isObject()) {
                    const QJsonValue output = answer->toObject().value(
                        QStringLiteral("hookSpecificOutput"));
                    if (output.isObject()) {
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
