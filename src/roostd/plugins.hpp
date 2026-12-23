#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/store.hpp"
#include "roostd/adapter_bridge.hpp"
#include "roostd/backend.hpp"
#include "roostd/bus_subscriptions.hpp"
#include "roostd/manifest.hpp"
#include "roostd/waiting_since.hpp"

namespace roost {

class Server;

// The plugins the user switched off: `plugins.disabled` of the `settings`
// document (design.md §8), a list of plugin ids.
struct DisabledPlugins {
    QStringList Ids;
    // Why the setting could not be used, for the problems of plugins.list;
    // empty when it could. Ids is empty then: nothing is disabled.
    QString Problem;
};

// Reads the setting from the store. A document that cannot be read, or a
// value that is not an array of strings, is a Problem and disables nothing; an
// absent value is no problem.
DisabledPlugins ReadDisabledPlugins(const Store& store);

// The plugins roostd serves (design.md §5): it loads them, keeps their
// backends running, routes commands to them and bridges to the agents they
// serve (§7). It adds to the server:
//
//   commands.run {command, args?}  the answer of the backend of the plugin
//                                  that owns the command, which gets the same
//                                  request
//   sessions.list                  {sessions, unavailable}: the sessions of
//                                  every agent, agent by agent in load order,
//                                  each {agent, id, title, agentTitle, cwd,
//                                  state, startedAt?}, title being the name
//                                  the user gave (SetSessionNames) or else the
//                                  agent's title,
//                                  and {agent, reason} for each agent whose
//                                  adapter failed to list them
//   plugins.list                   {plugins, problems, disabled,
//                                  disabledNames}: the loaded plugins in load
//                                  order, each {id, name, version, directory,
//                                  contributes}, the reason of each plugin
//                                  that did not load or lost a contribution,
//                                  the ids of the installed plugins that
//                                  plugins.disabled left out, and their names
//                                  as {id: name}, and the ids of those
//                                  that say experimental
//                                  (disabledExperimental)
//   plugins.reload                 reads the plugin directories again (Reload)
//                                  and answers as plugins.list
//
// and publishes on the bus:
//
//   plugins.changed {}    after plugins.reload or Reload, when the plugins.list
//                         answer is not the same as before; the reader asks
//                         plugins.list again
//   plugin.backendCrashed {plugin, reason, restartInMs}
//   plugin.backendGaveUp  {plugin, reason}
//   session.stateChanged  session (the fields of sessions.list), also for a
//                         session whose name changed, as a backend notifies it
//                         with session.stateChanged {agent, session} about an
//                         agent of its own plugin
//   session.removed       {agent, id}, as a backend notifies it with
//                         session.removed {agent, session: <id>} about an
//                         agent of its own plugin
//   session.listed        {agent}, as a backend notifies it with
//                         session.listed {agent} about an agent of its own
//                         plugin: its listing is complete, the events of the
//                         rows that listing changed have been sent. Under
//                         session.* to come after them: the bus keeps the
//                         order within one pattern only.
//   session.adapterStarted {plugin, agents}, when the backend of a plugin
//                         that serves agents started again after it stopped
//                         or failed to start: agents are the ones it owns. Its
//                         sessions may have changed while it was down, with
//                         no event to tell of it, so a listener lists them
//                         again. Under session.* to come after the last
//                         events of the process that is gone: the bus keeps
//                         the order within one pattern only.
//                         A reload also publishes it for agents that went to
//                         a plugin that was running (plugin: its id), or to no
//                         plugin (plugin: ""): the rows of a removed adapter
//                         go with the list.
//
// and gives the backend of a plugin its side of the bus (design.md §5):
//
//   bus.subscribe {pattern} -> {subscription}   requests of the backend, as
//   bus.unsubscribe {subscription} -> null      the socket side serves them
//   bus.event {subscription, name, payload}     roostd's notification to the
//                                               backend, for each event of a
//                                               subscription
//   bus.publish {name, payload?}                notification of the backend:
//                                               published as is if the name
//                                               starts with "<plugin id>.";
//                                               any other, an invalid one and
//                                               one that does not fit a frame
//                                               is dropped with a warning
//
// The subscriptions of a backend end when its process does; the restarted one
// subscribes again. A request for any other method is answered by what a
// service added with ServeBackends, as the store does for store.get and
// store.patch of the backend's own document; without one, MethodNotFound.
// sessions.list is answered to a backend as to a client, when the adapters
// have listed.
//
// The server must outlive it; after it is gone, commands.run fails with
// BackendUnavailable.
class PluginHost : public QObject {
    Q_OBJECT

public:
    explicit PluginHost(Server& server, BackendOptions options = {},
                        QObject* parent = nullptr);
    // Stops the backends.
    ~PluginHost() override;

    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    // Reads the setting of the plugins the user switched off, again at each
    // Reload.
    using DisabledReader = std::function<DisabledPlugins()>;

    // Loads the plugins found on the search path, in its order, and starts
    // their backends. A plugin that cannot load becomes a problem in
    // Registry(). A plugin whose id is in `disabled` is skipped, wherever on
    // the path it is, and is no problem; an id that is not installed does
    // nothing. A plugin found in one of the `builtIn` directories (the roots
    // of the search path, as given there) is built-in: plugins.list says
    // `builtIn: true` of it. The path, `builtIn` and `disabled` are kept for
    // Reload; with Load `disabled` is the same at each Reload, with LoadReading
    // it is read again.
    void Load(const QStringList& searchPath,
              const DisabledPlugins& disabled = {},
              const QStringList& builtIn = {});
    void LoadReading(const QStringList& searchPath, DisabledReader disabled,
                     const QStringList& builtIn = {});

    // Reads the plugin directories again, as Load did. A plugin that is gone
    // or whose directory, plugin.json or backend file changed gets its backend
    // stopped (a request it has not answered fails with BackendUnavailable),
    // and one that is new or changed gets a new backend; the backend of a
    // plugin that did not change runs on. A backend that gave up gets a new
    // try. A backend of an adapter plugin that a reload starts is announced
    // with session.adapterStarted. Registry() is the same object, with the new
    // content. If the plugins.list answer is not the same as before, the bus
    // gets plugins.changed {} and Changed() is emitted. Not offered to the
    // backends: one could destroy itself in its own request. Load comes first.
    void Reload();

    const PluginRegistry& Registry() const { return Registry_; }

    // Serves a method to the backends: the answer to a request of the backend
    // of plugin `pluginId`, at once (see Backend::SetRequestHandler). False if
    // the method is taken or is one of bus.*.
    using BackendMethod = std::function<rpc::Result(const QString& pluginId,
                                                    const QJsonValue& params)>;
    [[nodiscard]] bool ServeBackends(const QString& method,
                                     BackendMethod handler);
    // The same for a method that answers later, as session.send does.
    using AsyncBackendMethod = std::function<QFuture<rpc::Result>(
        const QString& pluginId, const QJsonValue& params)>;
    [[nodiscard]] bool ServeBackendsAsync(const QString& method,
                                          AsyncBackendMethod handler);

    // The names the user gave to sessions (`names` of the `sessions` document,
    // {"<agent>/<id>": "<name>"}): the sessions roostd serves carry the name
    // as `title` and the agent's title as `agentTitle`. A name that is new,
    // changed or dropped makes roostd send session.stateChanged for the
    // session, listed anew by its adapter, so a reader that has the session
    // updates without listing (not with announce false: the names of the
    // start). Entries that are not a key with a non-empty string are ignored.
    void SetSessionNames(const QJsonObject& names, bool announce = true);

    // The clock of WaitingSince: ms since the epoch. Defaults to the system
    // clock; a test passes its own.
    using Clock = std::function<qint64()>;
    void SetClock(Clock now) { Now_ = std::move(now); }

    // Null if the plugin has no backend or is not loaded.
    Backend* BackendOf(const QString& pluginId) const;

    // Null if no loaded plugin serves the agent.
    AdapterBridge* BridgeOf(const QString& agentId) const;

signals:
    // After each Reload, changed or not: what watches the plugin paths sets
    // them again.
    void Reloaded();

    // The plugins.list answer changed in a Reload, after plugins.changed is
    // published.
    void Changed();

private:
    // `announce`: a start counts as a restart for session.adapterStarted.
    void StartBackend(const PluginManifest& plugin, bool announce);
    // Reads the directories into a new registry and brings backends and
    // bridges to it; `reload` is Reload() (the change is told, not the start).
    void Rescan(bool reload);
    // The answer of plugins.list, not yet checked to fit a frame.
    QJsonObject ListJson() const;
    void OnNotified(const QString& pluginId, const QString& method,
                    const QJsonValue& params);
    // The answer of sessions.list: for the clients and for the backends.
    QFuture<rpc::Result> ListSessionsAnswer();
    void OnStateChanged(const QString& pluginId, const QJsonObject& params);
    void OnRemoved(const QString& pluginId, const QJsonObject& params);
    void OnListed(const QString& pluginId, const QJsonObject& params);
    void OnPublish(const QString& pluginId, const QJsonObject& params);
    QFuture<rpc::Result> OnBackendRequest(const QString& pluginId,
                                          Backend& backend,
                                          const QString& method,
                                          const QJsonValue& params);
    // Whether the plugin is the one that serves the agent.
    bool ServesAgent(const QString& pluginId, const QString& agent) const;
    // The session as served: the given name, if any, as the title, and when it
    // started to wait, if it is blocked, `ended` then holding for the whole
    // wait (WaitingSince). Counts as an observation of its state.
    QJsonObject Served(const AgentSession& session);
    // Lists the agents once and observes every row, so a session that waits
    // already is stamped now.
    void Seed(const QStringList& agents);
    // Tells the readers of a session with a changed name, as its adapter lists
    // it now.
    void AnnounceRenamed(const QString& key);

    Server& Server_;
    BackendOptions Options_;
    PluginRegistry Registry_;
    std::unordered_map<QString, std::unique_ptr<Backend>> Backends_;
    // What each backend subscribed to, gone before the backends: their
    // listeners write to them.
    std::unordered_map<QString, std::unique_ptr<BusSubscriptions>> Subscribed_;
    std::unordered_map<QString, AsyncBackendMethod> BackendMethods_;
    QHash<QString, QString> SessionNames_;
    WaitingSince Waiting_;
    Clock Now_ = [] { return QDateTime::currentMSecsSinceEpoch(); };
    // In load order. Declared after the backends, so gone before them.
    std::vector<std::unique_ptr<AdapterBridge>> Bridges_;
    QStringList SearchPath_;
    QStringList BuiltIn_;
    DisabledReader Disabled_;
    // By plugin id, of the plugins in Registry_.
    std::unordered_map<QString, QByteArray> Prints_;
    // The plugins whose backend gave up.
    QSet<QString> GaveUp_;
};

}  // namespace roost
