#pragma once

#include <QFuture>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include <expected>
#include <optional>
#include <vector>

#include "core/pty.hpp"
#include "core/rpc.hpp"

namespace roost {

class Backend;

// The states every agent's sessions share (design.md §7).
enum class EAgentState {
    Working,
    Blocked,  // waits for a human
    Idle,
    Done,
    Failed,
};

// A session of an agent, as roostd and the window see it.
struct AgentSession {
    QString Agent;
    QString Id;
    QString Title;
    QString WorkingDirectory;
    EAgentState State = EAgentState::Idle;
    // Milliseconds since the epoch; 0 if the agent does not tell.
    qint64 StartedAt = 0;
    // When the session was last active, milliseconds since the epoch; 0 if the
    // adapter does not tell.
    qint64 ActiveAt = 0;
    // The adapter knows the process of the session is gone; false if it is
    // alive or the adapter does not tell.
    bool Ended = false;
    // What a blocked, done or failed session waits for or did; empty if the
    // adapter does not tell.
    QString Detail;
    // https URLs of the pull requests of the session, from the adapter; empty
    // if it tells none.
    QStringList Prs;

    bool operator==(const AgentSession&) const = default;
};

// {agent, id, title, cwd, state, startedAt?, activeAt?, ended?, detail?, prs?},
// state
// in lowercase.
QJsonObject ToJson(const AgentSession& session);

// The session as roostd serves it (sessions.list, session.stateChanged): the
// row of ToJson with `title` being the name the user gave, if there is one,
// and `agentTitle` always the agent's own title. `waitingSince` (ms since the
// epoch, WaitingSince) is `waitingSince` of the row while the session is
// blocked; 0 leaves it out.
QJsonObject ToServedJson(const AgentSession& session, const QString& name,
                         qint64 waitingSince = 0);

// A session as an adapter sends it: {id, state, title?, cwd?, startedAt?,
// activeAt?, ended?, detail?, prs?}.
// Unknown keys are ignored.
std::expected<AgentSession, QString> SessionFromJson(const QString& agent,
                                                     const QJsonValue& value);

// An attach command as an adapter sends it: {program, args?, cwd?, env?},
// env being {NAME: value}; null if the session cannot be attached to.
std::expected<std::optional<PtySpec>, QString> AttachCommandFromJson(
    const QJsonValue& value);

// The AgentAdapter of design.md §7 for one agent, over JSON-RPC to the
// backend of the plugin that serves it. roostd asks the backend
//
//   agent.listSessions  {agent}           [session...]
//   agent.attachCommand {agent, session}  {program, args?, cwd?, env?} | null
//
// An answer that breaks this shape fails with InternalError; the backend's
// own errors come through as they are. The backend must outlive the bridge.
class AdapterBridge {
public:
    template <typename TValue>
    using Answer = std::expected<TValue, rpc::Error>;

    AdapterBridge(QString agent, QStringList capabilities, Backend& backend);

    const QString& Agent() const { return Agent_; }
    const QStringList& Capabilities() const { return Capabilities_; }

    // In the order the adapter gives; no session twice.
    QFuture<Answer<std::vector<AgentSession>>> ListSessions();

    QFuture<Answer<std::optional<PtySpec>>> AttachCommand(
        const QString& sessionId);

private:
    QString Agent_;
    QStringList Capabilities_;
    Backend& Backend_;
};

}  // namespace roost
