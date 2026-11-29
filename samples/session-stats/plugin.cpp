// The library side of session-stats: on init it subscribes the changes of the
// sessions, then lists them once; the counters are in stats.hpp.
// ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION come from roost_add_plugin.
#include <roost/plugin.hpp>
#include <roost/plugin_qt.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <stdexcept>
#include <string>

#include "stats.hpp"

namespace {

using roost::sdk::ELogLevel;
using session_stats::Stats;

// The key and the state of a session row {agent, id, state, ...}; false for a
// row without them.
bool ReadRow(const QJsonObject& row, Stats::Key* key, std::string* state) {
    const QString agent = row.value(QStringLiteral("agent")).toString();
    const QString id = row.value(QStringLiteral("id")).toString();
    const QString current = row.value(QStringLiteral("state")).toString();
    if (id.isEmpty()) {
        return false;
    }
    *key = {agent.toStdString(), id.toStdString()};
    *state = current.toStdString();
    return true;
}

class SessionStatsPlugin {
public:
    explicit SessionStatsPlugin(roost::sdk::Host& host) : Host_(host) {
        Stats& stats = session_stats::GetStats();
        stats.Reset();
        // Subscribed before the listing: an event that comes before its answer
        // is newer than the answer, Stats::Seed leaves its session alone.
        Changed_ = host.Subscribe(
            "session.stateChanged", [](const roost::sdk::Event& event) {
                Stats::Key key;
                std::string state;
                if (ReadRow(roost::sdk::qt::ParseJson(event.Payload).toObject(),
                            &key, &state) &&
                    !state.empty()) {
                    session_stats::GetStats().Set(key, state);
                }
            });
        Removed_ = host.Subscribe("session.removed", [](const roost::sdk::Event&
                                                            event) {
            const QJsonObject removed =
                roost::sdk::qt::ParseJson(event.Payload).toObject();
            session_stats::GetStats().Remove(
                {removed.value(QStringLiteral("agent"))
                     .toString()
                     .toStdString(),
                 removed.value(QStringLiteral("id")).toString().toStdString()});
        });
        if (!Changed_ || !Removed_) {
            throw std::runtime_error("cannot subscribe the sessions");
        }
        const bool asked =
            host.Call("sessions.list", {}, [this](roost::sdk::Reply reply) {
                if (!reply.Ok) {
                    Host_.Log(ELogLevel::Warning,
                              "sessions.list: " + reply.Failure.Message);
                    return;
                }
                const QJsonArray rows = roost::sdk::qt::ParseJson(reply.Result)
                                            .toObject()
                                            .value(QStringLiteral("sessions"))
                                            .toArray();
                for (const QJsonValue& row : rows) {
                    Stats::Key key;
                    std::string state;
                    if (ReadRow(row.toObject(), &key, &state) &&
                        !state.empty()) {
                        session_stats::GetStats().Seed(key, state);
                    }
                }
            }) != 0;
        if (!asked) {
            throw std::runtime_error("sessions.list refused");
        }
    }

private:
    roost::sdk::Host& Host_;
    roost::sdk::Subscription Changed_;
    roost::sdk::Subscription Removed_;
};

}  // namespace

ROOST_PLUGIN_CLASS(SessionStatsPlugin)
