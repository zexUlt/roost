#include "roostd/plugins.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>

#include <memory>
#include <utility>

#include "core/protocol.hpp"
#include "roostd/server.hpp"

namespace roost {

namespace {

rpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        rpc::Error::FromCode(rpc::EErrorCode::InvalidParams, message));
}

rpc::Result Unavailable(const QString& message) {
    return std::unexpected(
        protocol::MakeError(protocol::EErrorCode::BackendUnavailable, message));
}

}  // namespace

PluginHost::PluginHost(Server& server, BackendOptions options, QObject* parent)
    : QObject(parent), Server_(server), Options_(options) {
    // The handler stays with the server; it finds the host gone, if it is.
    const QPointer<PluginHost> self(this);
    const bool registered = Server_.Register(
        QStringLiteral("commands.run"),
        [self](const rpc::Call& call) -> QFuture<rpc::Result> {
            const QJsonObject params = call.Params.toObject();
            const QJsonValue command = params.value(QStringLiteral("command"));
            if (!command.isString()) {
                return rpc::Ready(InvalidParams(QStringLiteral(
                    "commands.run takes {command, args?}: a command id and "
                    "any JSON value")));
            }
            if (!self) {
                return rpc::Ready(
                    Unavailable(QStringLiteral("plugins are not loaded")));
            }
            const PluginManifest* owner =
                self->Registry_.CommandOwner(command.toString());
            if (owner == nullptr) {
                return rpc::Ready(
                    InvalidParams(QStringLiteral("no plugin has command %1")
                                      .arg(command.toString())));
            }
            Backend* backend = self->BackendOf(owner->Id);
            if (backend == nullptr) {
                return rpc::Ready(Unavailable(
                    QStringLiteral("plugin %1 has no backend").arg(owner->Id)));
            }
            QJsonObject request{{QStringLiteral("command"), command}};
            const QJsonValue args = params.value(QStringLiteral("args"));
            if (!args.isUndefined()) {
                request.insert(QStringLiteral("args"), args);
            }
            return backend->Request(QStringLiteral("commands.run"), request);
        });
    Q_ASSERT(registered);
    const bool listing = Server_.Register(
        QStringLiteral("sessions.list"),
        [self](const rpc::Call& /*call*/) -> QFuture<rpc::Result> {
            if (!self) {
                return rpc::Ready(
                    Unavailable(QStringLiteral("plugins are not loaded")));
            }
            using Listed = AdapterBridge::Answer<std::vector<AgentSession>>;
            QStringList agents;
            QList<QFuture<Listed>> listed;
            for (const auto& bridge : self->Bridges_) {
                agents.append(bridge->Agent());
                listed.append(bridge->ListSessions());
            }
            if (listed.isEmpty()) {
                return rpc::Ready(QJsonObject{
                    {QStringLiteral("sessions"), QJsonArray()},
                    {QStringLiteral("unavailable"), QJsonArray()},
                });
            }
            return QtFuture::whenAll(listed.begin(), listed.end())
                .then(QtFuture::Launch::Sync,
                      [agents](
                          const QList<QFuture<Listed>>& done) -> rpc::Result {
                          QJsonArray sessions;
                          QJsonArray unavailable;
                          for (qsizetype i = 0; i < done.size(); ++i) {
                              const Listed answer = done[i].result();
                              if (!answer) {
                                  const rpc::Error& error = answer.error();
                                  unavailable.append(QJsonObject{
                                      {QStringLiteral("agent"), agents[i]},
                                      {QStringLiteral("reason"),
                                       error.Message.isEmpty()
                                           ? QStringLiteral("error %1")
                                                 .arg(error.Code)
                                           : error.Message},
                                  });
                                  continue;
                              }
                              for (const AgentSession& session : *answer) {
                                  sessions.append(ToJson(session));
                              }
                          }
                          const QJsonObject list{
                              {QStringLiteral("sessions"), sessions},
                              {QStringLiteral("unavailable"), unavailable},
                          };
                          // Refused rather than closing the connection.
                          if (!Server::AnswerFitsAFrame(list)) {
                              return std::unexpected(rpc::Error::FromCode(
                                  rpc::EErrorCode::InternalError,
                                  QStringLiteral("the session list does not "
                                                 "fit a frame")));
                          }
                          return list;
                      });
        });
    Q_ASSERT(listing);
    const bool plugins = Server_.Register(
        QStringLiteral("plugins.list"),
        [self](const rpc::Call& /*call*/) -> QFuture<rpc::Result> {
            if (!self) {
                return rpc::Ready(
                    Unavailable(QStringLiteral("plugins are not loaded")));
            }
            QJsonArray loaded;
            for (const PluginManifest& plugin : self->Registry_.Plugins()) {
                QJsonObject entry{
                    {QStringLiteral("id"), plugin.Id},
                    {QStringLiteral("name"), plugin.Name},
                    {QStringLiteral("version"), plugin.Version},
                    {QStringLiteral("directory"), plugin.Directory},
                    {QStringLiteral("contributes"), plugin.Contributes},
                };
                // Only when declared. The window reads an absent key and an
                // empty object the same way: nothing to add to the import
                // path.
                if (plugin.Native) {
                    QJsonObject native;
                    if (!plugin.Native->Qt.isEmpty()) {
                        native.insert(QStringLiteral("qt"), plugin.Native->Qt);
                    }
                    if (!plugin.Native->QmlImportPath.isEmpty()) {
                        native.insert(QStringLiteral("qmlImportPath"),
                                      plugin.Native->QmlImportPath);
                    }
                    if (!plugin.Native->Library.isEmpty()) {
                        native.insert(QStringLiteral("library"),
                                      plugin.Native->Library);
                        native.insert(QStringLiteral("sdk"),
                                      plugin.Native->Sdk);
                    }
                    entry.insert(QStringLiteral("native"), native);
                }
                loaded.append(entry);
            }
            QJsonObject disabledNames;
            for (const auto& [id, name] :
                 self->Registry_.DisabledNames().asKeyValueRange()) {
                disabledNames.insert(id, name);
            }
            const QJsonObject list{
                {QStringLiteral("plugins"), loaded},
                {QStringLiteral("problems"),
                 QJsonArray::fromStringList(self->Registry_.Problems())},
                {QStringLiteral("disabled"),
                 QJsonArray::fromStringList(self->Registry_.Disabled())},
                {QStringLiteral("disabledNames"), disabledNames},
            };
            // Refused rather than closing the connection.
            if (!Server::AnswerFitsAFrame(list)) {
                return rpc::Ready(std::unexpected(rpc::Error::FromCode(
                    rpc::EErrorCode::InternalError,
                    QStringLiteral("the plugin list does not fit a frame"))));
            }
            return rpc::Ready(list);
        });
    Q_ASSERT(plugins);
    Q_UNUSED(registered);
    Q_UNUSED(listing);
    Q_UNUSED(plugins);
}

PluginHost::~PluginHost() = default;

DisabledPlugins ReadDisabledPlugins(const Store& store) {
    const auto settings = store.Load(QStringLiteral("settings"));
    if (!settings) {
        return {.Ids = {},
                .Problem = QStringLiteral("settings: %1; no plugin is disabled")
                               .arg(settings.error())};
    }
    const QJsonValue plugins = settings->value(QStringLiteral("plugins"));
    if (plugins.isUndefined() || plugins.isNull()) {
        return {};
    }
    const QString malformed = QStringLiteral(
        "settings: plugins.disabled is not an array of plugin ids; no plugin "
        "is disabled");
    if (!plugins.isObject()) {
        return {.Ids = {}, .Problem = malformed};
    }
    const QJsonValue disabled =
        plugins.toObject().value(QStringLiteral("disabled"));
    if (disabled.isUndefined() || disabled.isNull()) {
        return {};
    }
    if (!disabled.isArray()) {
        return {.Ids = {}, .Problem = malformed};
    }
    QStringList ids;
    for (const QJsonValue& id : disabled.toArray()) {
        if (!id.isString()) {
            return {.Ids = {}, .Problem = malformed};
        }
        ids.append(id.toString());
    }
    return {.Ids = ids, .Problem = {}};
}

void PluginHost::Load(const QStringList& searchPath,
                      const DisabledPlugins& disabled) {
    if (Loaded_) {
        return;
    }
    Loaded_ = true;
    if (!disabled.Problem.isEmpty()) {
        Registry_.AddProblem(disabled.Problem);
    }
    for (const QString& directory : FindPluginDirectories(searchPath)) {
        auto manifest = LoadManifest(directory);
        if (!manifest) {
            Registry_.AddProblem(manifest.error());
            continue;
        }
        if (disabled.Ids.contains(manifest->Id)) {
            qInfo("roostd: plugin %s is disabled by the settings",
                  qUtf8Printable(manifest->Id));
            Registry_.AddDisabled(manifest->Id, manifest->Name);
            continue;
        }
        Registry_.Add(*std::move(manifest));
    }
    for (const PluginManifest& plugin : Registry_.Plugins()) {
        if (plugin.Backend.isEmpty()) {
            continue;
        }
        StartBackend(plugin);
        for (const PluginAgent& agent : plugin.Agents) {
            // An agent lost to an earlier plugin stays with that one; one
            // the plugin declares twice gets one bridge.
            if (Registry_.AgentOwner(agent.Id) == &plugin &&
                BridgeOf(agent.Id) == nullptr) {
                Bridges_.push_back(std::make_unique<AdapterBridge>(
                    agent.Id, agent.Capabilities, *BackendOf(plugin.Id)));
            }
        }
    }
}

Backend* PluginHost::BackendOf(const QString& pluginId) const {
    const auto it = Backends_.find(pluginId);
    return it == Backends_.end() ? nullptr : it->second.get();
}

AdapterBridge* PluginHost::BridgeOf(const QString& agentId) const {
    for (const auto& bridge : Bridges_) {
        if (bridge->Agent() == agentId) {
            return bridge.get();
        }
    }
    return nullptr;
}

void PluginHost::OnNotified(const QString& pluginId, const QString& method,
                            const QJsonValue& params) {
    if (method == QStringLiteral("session.stateChanged")) {
        OnStateChanged(pluginId, params.toObject());
    } else if (method == QStringLiteral("session.removed")) {
        OnRemoved(pluginId, params.toObject());
    } else if (method == QStringLiteral("session.listed")) {
        OnListed(pluginId, params.toObject());
    } else if (method == QStringLiteral("bus.publish")) {
        OnPublish(pluginId, params.toObject());
    }
}

rpc::Result PluginHost::OnBackendRequest(const QString& pluginId,
                                         Backend& backend,
                                         const QString& method,
                                         const QJsonValue& params) {
    BusSubscriptions& subscribed = *Subscribed_.at(pluginId);
    if (method == QStringLiteral("bus.subscribe")) {
        // The listener lives as long as the subscription, which ends before
        // the backend is deleted.
        return subscribed.HandleSubscribe(
            params, [&backend](EventBus::SubscriptionId id, const QString& name,
                               const QJsonValue& payload) {
                backend.Notify(QStringLiteral("bus.event"),
                               QJsonObject{
                                   {QStringLiteral("subscription"),
                                    static_cast<qint64>(id)},
                                   {QStringLiteral("name"), name},
                                   {QStringLiteral("payload"), payload},
                               });
            });
    }
    if (method == QStringLiteral("bus.unsubscribe")) {
        return subscribed.HandleUnsubscribe(params);
    }
    if (const auto served = BackendMethods_.find(method);
        served != BackendMethods_.end()) {
        return served->second(pluginId, params);
    }
    return std::unexpected(rpc::Error::FromCode(
        rpc::EErrorCode::MethodNotFound,
        QStringLiteral("Method not found: %1").arg(method)));
}

bool PluginHost::ServeBackends(const QString& method, BackendMethod handler) {
    if (method.startsWith(QStringLiteral("bus."))) {
        return false;
    }
    return BackendMethods_.emplace(method, std::move(handler)).second;
}

void PluginHost::OnPublish(const QString& pluginId, const QJsonObject& params) {
    const QJsonValue given = params.value(QStringLiteral("name"));
    if (!given.isString() || !EventBus::IsValidName(given.toString())) {
        qWarning(
            "roostd: the backend of %s published an event without a valid "
            "name",
            qUtf8Printable(pluginId));
        return;
    }
    const QString name = given.toString();
    if (!name.startsWith(pluginId + u'.')) {
        qWarning(
            "roostd: the backend of %s published event %s, which is not "
            "under %s.",
            qUtf8Printable(pluginId), qUtf8Printable(name),
            qUtf8Printable(pluginId));
        return;
    }
    const QJsonValue payload = params.value(QStringLiteral("payload"));
    const QJsonValue published = payload.isUndefined() ? QJsonValue() : payload;
    if (!Server::EventFitsAFrame(name, published)) {
        qWarning(
            "roostd: the backend of %s published event %s, too big for a "
            "frame",
            qUtf8Printable(pluginId), qUtf8Printable(name));
        return;
    }
    Server_.Bus().Publish(name, published);
}

bool PluginHost::ServesAgent(const QString& pluginId,
                             const QString& agent) const {
    const PluginManifest* owner = Registry_.AgentOwner(agent);
    return owner != nullptr && owner->Id == pluginId;
}

void PluginHost::OnStateChanged(const QString& pluginId,
                                const QJsonObject& params) {
    const QString agent = params.value(QStringLiteral("agent")).toString();
    if (!ServesAgent(pluginId, agent)) {
        qWarning(
            "roostd: the backend of %s told the state of agent \"%s\", "
            "which it does not serve",
            qUtf8Printable(pluginId), qUtf8Printable(agent));
        return;
    }
    const auto session =
        SessionFromJson(agent, params.value(QStringLiteral("session")));
    if (!session) {
        qWarning("roostd: the backend of %s told a bad session state: %s",
                 qUtf8Printable(pluginId), qUtf8Printable(session.error()));
        return;
    }
    const QString event = QStringLiteral("session.stateChanged");
    const QJsonObject payload = ToJson(*session);
    if (!Server::EventFitsAFrame(event, payload)) {
        qWarning(
            "roostd: the backend of %s told a session state too big for "
            "a frame",
            qUtf8Printable(pluginId));
        return;
    }
    Server_.Bus().Publish(event, payload);
}

void PluginHost::OnRemoved(const QString& pluginId, const QJsonObject& params) {
    const QString agent = params.value(QStringLiteral("agent")).toString();
    if (!ServesAgent(pluginId, agent)) {
        qWarning(
            "roostd: the backend of %s told the removal of a session of "
            "agent \"%s\", which it does not serve",
            qUtf8Printable(pluginId), qUtf8Printable(agent));
        return;
    }
    const QString id = params.value(QStringLiteral("session")).toString();
    if (id.isEmpty()) {
        qWarning(
            "roostd: the backend of %s told a removal without a session id",
            qUtf8Printable(pluginId));
        return;
    }
    const QString event = QStringLiteral("session.removed");
    const QJsonObject payload{
        {QStringLiteral("agent"), agent},
        {QStringLiteral("id"), id},
    };
    if (!Server::EventFitsAFrame(event, payload)) {
        qWarning("roostd: the backend of %s told a removal too big for a frame",
                 qUtf8Printable(pluginId));
        return;
    }
    Server_.Bus().Publish(event, payload);
}

void PluginHost::OnListed(const QString& pluginId, const QJsonObject& params) {
    const QString agent = params.value(QStringLiteral("agent")).toString();
    if (!ServesAgent(pluginId, agent)) {
        qWarning(
            "roostd: the backend of %s told the end of a listing of agent "
            "\"%s\", which it does not serve",
            qUtf8Printable(pluginId), qUtf8Printable(agent));
        return;
    }
    Server_.Bus().Publish(QStringLiteral("session.listed"),
                          QJsonObject{{QStringLiteral("agent"), agent}});
}

void PluginHost::StartBackend(const PluginManifest& plugin) {
    auto backend = std::make_unique<Backend>(plugin.Id, plugin.Backend,
                                             plugin.Directory, Options_);
    const QString id = plugin.Id;
    connect(backend.get(), &Backend::Crashed, this,
            [this, id](const QString& reason, qint64 restartInMs) {
                qWarning(
                    "roostd: the backend of %s %s; restarting it in %lld "
                    "ms",
                    qUtf8Printable(id), qUtf8Printable(reason),
                    static_cast<long long>(restartInMs));
                Server_.Bus().Publish(
                    QStringLiteral("plugin.backendCrashed"),
                    QJsonObject{
                        {QStringLiteral("plugin"), id},
                        {QStringLiteral("reason"), reason},
                        {QStringLiteral("restartInMs"), restartInMs},
                    });
            });
    // Subscriptions of a process that is gone must not outlive it: the
    // restarted one subscribes again, and would get each event twice.
    auto subscribed = std::make_unique<BusSubscriptions>(Server_.Bus());
    BusSubscriptions* const subscriptions = subscribed.get();
    Subscribed_.emplace(id, std::move(subscribed));
    connect(
        backend.get(), &Backend::Crashed, this,
        [subscriptions](const QString&, qint64) { subscriptions->Clear(); });
    connect(backend.get(), &Backend::GaveUp, this,
            [subscriptions](const QString&) { subscriptions->Clear(); });
    backend->SetRequestHandler(
        [this, id, raw = backend.get()](const QString& method,
                                        const QJsonValue& params) {
            return OnBackendRequest(id, *raw, method, params);
        });
    connect(backend.get(), &Backend::GaveUp, this,
            [this, id](const QString& reason) {
                qWarning("roostd: gave up on the backend of %s: %s",
                         qUtf8Printable(id), qUtf8Printable(reason));
                Server_.Bus().Publish(QStringLiteral("plugin.backendGaveUp"),
                                      QJsonObject{
                                          {QStringLiteral("plugin"), id},
                                          {QStringLiteral("reason"), reason},
                                      });
            });
    connect(backend.get(), &Backend::Notified, this,
            [this, id](const QString& method, const QJsonValue& params) {
                OnNotified(id, method, params);
            });
    // The agents of the plugin, by the rule of Load(): a restarted adapter does
    // not tell what changed while it was down, so the window is told of the
    // restart and lists the sessions of these agents again.
    QJsonArray agents;
    QStringList seen;
    for (const PluginAgent& agent : plugin.Agents) {
        if (Registry_.AgentOwner(agent.Id) == &plugin &&
            !seen.contains(agent.Id)) {
            seen.append(agent.Id);
            agents.append(agent.Id);
        }
    }
    if (!agents.isEmpty()) {
        // A start that follows a stop is a restart, whether the process ran
        // before or failed to start (then QProcess::started never fired for
        // it). The very first successful start, with nothing before it, is not.
        const auto stopped = std::make_shared<bool>(false);
        connect(backend.get(), &Backend::Crashed, this,
                [stopped](const QString&, qint64) { *stopped = true; });
        connect(backend.get(), &Backend::Started, this,
                [this, id, agents, stopped]() {
                    if (!std::exchange(*stopped, false)) {
                        return;
                    }
                    qInfo("roostd: the backend of %s is running again",
                          qUtf8Printable(id));
                    Server_.Bus().Publish(
                        QStringLiteral("session.adapterStarted"),
                        QJsonObject{
                            {QStringLiteral("plugin"), id},
                            {QStringLiteral("agents"), agents},
                        });
                });
    }
    backend->Start();
    Backends_.emplace(id, std::move(backend));
}

}  // namespace roost
