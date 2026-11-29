// The library side of session-stats: on init it subscribes the changes of the
// sessions and lists them; the counters are in stats.hpp.
// ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION come from roost_add_plugin.
#include <roost/plugin.hpp>
#include <roost/plugin_qt.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "stats.hpp"

namespace {

using roost::sdk::ELogLevel;
using session_stats::Stats;

// The pause before a list is asked again, as the window's (SessionService):
// it doubles after each answer that is not whole, up to the largest.
constexpr int FIRST_RELIST_MS = 500;
constexpr int MAX_RELIST_MS = 30000;

std::string TextOf(const QJsonObject& object, const QString& name) {
    return object.value(name).toString().toStdString();
}

// The key of a session row {agent, id, ...}; false for a row without an id.
bool ReadKey(const QJsonObject& row, Stats::Key* key) {
    *key = {TextOf(row, QStringLiteral("agent")),
            TextOf(row, QStringLiteral("id"))};
    return !key->second.empty();
}

class SessionStatsPlugin {
public:
    explicit SessionStatsPlugin(roost::sdk::Host& host) : Host_(host) {
        session_stats::GetStats().Reset();
        // Everything is subscribed before the first list: what comes before
        // its request is older than the answer, what comes after is newer
        // (Stats::EndList).
        Changed_ = host.Subscribe(
            "session.stateChanged", [](const roost::sdk::Event& event) {
                const QJsonObject row =
                    roost::sdk::qt::ParseJson(event.Payload).toObject();
                Stats::Key key;
                const std::string state = TextOf(row, QStringLiteral("state"));
                if (ReadKey(row, &key) && !state.empty()) {
                    session_stats::GetStats().Set(key, state);
                }
            });
        Removed_ = host.Subscribe(
            "session.removed", [](const roost::sdk::Event& event) {
                Stats::Key key;
                if (ReadKey(roost::sdk::qt::ParseJson(event.Payload).toObject(),
                            &key)) {
                    session_stats::GetStats().Remove(key);
                }
            });
        // A restarted adapter changed sessions without telling: read them
        // again.
        Restarted_ = host.Subscribe("session.adapterStarted",
                                    [this](const roost::sdk::Event&) {
                                        if (!List()) {
                                            Settled();
                                        }
                                    });
        // The connection to roostd: while it is lost the subscriptions are
        // renewed by the window and the sessions are not known; when it is back
        // the events of the time between are lost, so the list is read again.
        // The window says window.changed for the focus too: only a change of
        // `connected` is a change of the connection.
        Window_ = host.Subscribe(
            "window.changed", [this](const roost::sdk::Event& event) {
                const bool connected = roost::sdk::qt::ParseJson(event.Payload)
                                           .toObject()
                                           .value(QStringLiteral("connected"))
                                           .toBool(true);
                if (connected == std::exchange(Connected_, connected)) {
                    return;
                }
                Relist_.stop();
                if (!connected) {
                    session_stats::GetStats().Reset();
                } else if (!List()) {
                    Settled();
                }
            });
        if (!Changed_ || !Removed_ || !Restarted_ || !Window_) {
            throw std::runtime_error("cannot subscribe the sessions");
        }
        Relist_.setSingleShot(true);
        QObject::connect(&Relist_, &QTimer::timeout, [this] {
            if (!List()) {
                Settled();
            }
        });
        if (!List()) {
            throw std::runtime_error("sessions.list refused");
        }
    }

    // The plugin closes: no timer runs on, and the QML objects that stay in
    // the engine show nothing instead of numbers that nobody keeps true.
    ~SessionStatsPlugin() {
        Relist_.stop();
        session_stats::GetStats().Reset();
    }

    SessionStatsPlugin(const SessionStatsPlugin&) = delete;
    SessionStatsPlugin& operator=(const SessionStatsPlugin&) = delete;

private:
    // Asks for the sessions; false if roost refused the call.
    bool List() {
        // One retry at a time: this list decides about the next.
        Relist_.stop();
        const Stats::Ticket ticket = session_stats::GetStats().BeginList();
        const bool asked = Host_.Call("sessions.list", {},
                                      [this, ticket](roost::sdk::Reply reply) {
                                          OnListed(ticket, reply);
                                      }) != 0;
        if (!asked) {
            session_stats::GetStats().FailList(ticket);
            Host_.Log(ELogLevel::Warning, "sessions.list refused");
        }
        return asked;
    }

    void OnListed(const Stats::Ticket& ticket, const roost::sdk::Reply& reply) {
        Stats& stats = session_stats::GetStats();
        bool current = false;
        if (reply.Ok) {
            const QJsonObject answer =
                roost::sdk::qt::ParseJson(reply.Result).toObject();
            Stats::Rows rows;
            for (const QJsonValue& value :
                 answer.value(QStringLiteral("sessions")).toArray()) {
                const QJsonObject row = value.toObject();
                Stats::Key key;
                const std::string state = TextOf(row, QStringLiteral("state"));
                if (ReadKey(row, &key) && !state.empty()) {
                    rows.emplace_back(key, state);
                }
            }
            std::vector<std::string> unavailable;
            for (const QJsonValue& value :
                 answer.value(QStringLiteral("unavailable")).toArray()) {
                unavailable.push_back(
                    TextOf(value.toObject(), QStringLiteral("agent")));
            }
            current = stats.EndList(ticket, rows, unavailable);
        } else {
            Host_.Log(ELogLevel::Warning,
                      "sessions.list: " + reply.Failure.Message);
            current = stats.FailList(ticket);
        }
        if (current) {
            Settled();
        }
    }

    // After an answer: with no other list out, a list that is not whole (never
    // answered, or an agent gave nothing) is asked again, after a pause that
    // doubles; a whole one ends the retries.
    void Settled() {
        const Stats& stats = session_stats::GetStats();
        if (stats.ListsOut() > 0 || !Connected_) {
            return;
        }
        if (stats.Loaded() && stats.Unavailable().empty()) {
            Delay_ = FIRST_RELIST_MS;
            return;
        }
        Relist_.start(Delay_);
        Delay_ = std::min(Delay_ * 2, MAX_RELIST_MS);
    }

    roost::sdk::Host& Host_;
    roost::sdk::Subscription Changed_;
    roost::sdk::Subscription Removed_;
    roost::sdk::Subscription Restarted_;
    roost::sdk::Subscription Window_;
    QTimer Relist_;
    int Delay_ = FIRST_RELIST_MS;
    bool Connected_ = true;
};

}  // namespace

ROOST_PLUGIN_CLASS(SessionStatsPlugin)
