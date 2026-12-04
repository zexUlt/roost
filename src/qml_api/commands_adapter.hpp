#pragma once

#include <QtQml/qqmlregistration.h>
#include <QJSEngine>
#include <QJSValue>
#include <QObject>
#include <QSet>
#include <QString>

#include "api/api.hpp"
#include "qml_api/calling_context.hpp"

namespace roost {

// Roost.commands: commands.run of the dispatcher, and the handlers of commands
// that the window runs itself (registerCommand).
class CommandsAdapter : public QObject {
    Q_OBJECT
    QML_ANONYMOUS

public:
    // What a handler of registerCommand returns to decline the run.
    Q_PROPERTY(QJSValue decline READ decline CONSTANT)
    // What started the run that the handler in progress serves: `palette`, or
    // `key:<when>` for a key of the table (`<when>` is the panel type of the
    // binding, empty for a key of the window), or empty for any other run. Read
    // it inside a handler only; it is empty outside one.
    Q_PROPERTY(QString origin READ origin CONSTANT)

    CommandsAdapter(api::Api& api, QJSEngine& engine, const CallOwners& owners,
                    QObject* parent);

    [[nodiscard]] QJSValue decline() const { return Decline_; }
    [[nodiscard]] QString origin() const { return Api_.Commands().Origin(); }

    // callback(error, result): the answer of the backend of the command's
    // plugin. args is any JSON value, or absent. Without a callback a failure
    // is only logged: the call is not a person's, and the strip of the window
    // neither shows it nor loses the error it has.
    Q_INVOKABLE void run(const QString& command,
                         const QJSValue& args = QJSValue(),
                         const QJSValue& callback = QJSValue());

    // The command that a person starts (a palette row, a button of a head):
    // it goes through CommandService::RunByPerson, so that its failure is
    // shown by the window in the strip (`Failed`) and not only logged, and the
    // next one takes the line away. Nobody reads its answer.
    // `origin` is what the handler reads as `Roost.commands.origin`: `palette`
    // for the palette; absent for a button.
    Q_INVOKABLE void runByPerson(const QString& command,
                                 const QJSValue& args = QJSValue(),
                                 const QString& origin = QString());

    // Gives the command a handler written in QML: `handler(args)` runs in the
    // window when the command is run (by a key, the palette or `run`), without
    // a request to roostd; its return value is the answer (undefined is null),
    // a throw is an error. The handler lives as long as the caller does, as a
    // call of `run` does (the calling panel's owner, design.md §5): it is
    // removed when the panel is torn down; in the shell it lives as long as
    // the window. A command may have handlers of several panels: the one
    // whose panel has the keyboard focus runs; if none of them has it, the
    // panel that had it last; failing that, or for a handler set outside a
    // panel, the most recent live one. A handler that returns `decline` (the
    // property of this object) leaves the run to the next handler of the
    // command, in the same order, and after the last to roostd, with the args
    // as given: a panel acts on the command only when it fits it (for
    // example, only without args). Returns
    // false, and the handler is not set, if the id is empty or the caller is
    // being torn down. A handler that is not a function throws TypeError. The
    // name is not `register`: that is a C++ keyword, and moc names the method
    // as it is written.
    Q_INVOKABLE bool registerCommand(const QString& command,
                                     const QJSValue& handler);

private:
    api::Api& Api_;
    QJSEngine& Engine_;
    const CallOwners& Owners_;
    // The owners whose panel is watched for the focus.
    QSet<const QObject*> FocusWatched_;
    // The one object that a handler returns to decline; compared by identity.
    QJSValue Decline_;
};

}  // namespace roost
