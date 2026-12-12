// PluginHost::Reload and plugins.reload: the plugin directories read again,
// with the real PluginHost, Server and fixture backends of this process; the
// keymap that follows the plugins runs in the real roostd.

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <signal.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <memory>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "roostd/plugin_directory_watcher.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"

using namespace roost;
using namespace std::chrono_literals;

namespace {

constexpr int TIMEOUT_MS = 10000;

constexpr int UNAVAILABLE =
    static_cast<int>(protocol::EErrorCode::BackendUnavailable);

template <typename TValue>
bool WaitFor(const QFuture<TValue>& future) {
    return QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS);
}

BackendOptions Fast() {
    return BackendOptions{
        .FirstRestartDelay = 10ms,
        .MaxRestartDelay = 10ms,
        .MaxRestarts = 5,
        .StableRun = 60s,
        .StopTimeout = 1s,
    };
}

bool IsAlive(qint64 pid) {
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
}

// A plugin directory under `root`; the backend of the fixture, if `backend`.
// Written again, it changes the manifest and leaves the backend link.
bool WritePlugin(const QString& root, const QString& directoryName,
                 const QString& id, const QStringList& commands,
                 const QString& version = "1", bool backend = true,
                 const QStringList& agents = {}) {
    const QDir directory(root + u'/' + directoryName);
    QJsonArray declared;
    for (const QString& command : commands) {
        declared.append(QJsonObject{{"id", command}, {"title", command}});
    }
    QJsonArray declaredAgents;
    for (const QString& agent : agents) {
        declaredAgents.append(QJsonObject{
            {"id", agent}, {"capabilities", QJsonArray{"nativeTuiAttach"}}});
    }
    QJsonObject contributes{{"commands", declared}};
    if (!agents.isEmpty()) {
        contributes.insert("agents", declaredAgents);
    }
    QJsonObject manifest{
        {"id", id},
        {"version", version},
        {"api", PLUGIN_API},
        {"contributes", contributes},
    };
    if (backend) {
        if (!directory.mkpath(".") ||
            (!QFileInfo::exists(directory.filePath("backend")) &&
             !QFile::link(FIXTURE_BACKEND_PATH,
                          directory.filePath("backend")))) {
            return false;
        }
        manifest.insert("backend",
                        QJsonObject{{"command", QJsonArray{"backend"}}});
    }
    QFile file(directory.filePath("plugin.json"));
    return directory.mkpath(".") && file.open(QIODevice::WriteOnly) &&
           file.write(QJsonDocument(manifest).toJson()) > 0;
}

}  // namespace

class PluginsReloadTest : public QObject {
    Q_OBJECT

private:
    QString Root() const { return Dir_->filePath("plugins"); }

    bool Add(const QString& id, const QStringList& commands,
             const QString& version = "1") {
        return WritePlugin(Root(), id, id, commands, version);
    }

    bool Start(const QStringList& path = {}) {
        Server_ = std::make_unique<Server>();
        if (!Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Host_ = std::make_unique<PluginHost>(*Server_, Options_);
        // Read again at each reload, as roostd's main does.
        Host_->LoadReading(path.isEmpty() ? QStringList{Root()} : path, [this] {
            return DisabledPlugins{.Ids = DisabledIds_, .Problem = {}};
        });
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Dir_->filePath("roostd.sock"));
        return WaitFor(hello) && hello.result();
    }

    rpc::Result Call(const QString& method,
                     const QJsonValue& params = QJsonValue::Undefined) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    static QStringList IdsOf(const rpc::Result& answer) {
        QStringList ids;
        if (answer) {
            for (const QJsonValue& plugin :
                 answer->toObject().value("plugins").toArray()) {
                ids.append(plugin.toObject().value("id").toString());
            }
        }
        return ids;
    }

    qint64 PidOf(const QString& id) const {
        return Host_->BackendOf(id)->ProcessId();
    }

    // The name and payload of the first event the client got.
    static QJsonObject FirstEvent(const QSignalSpy& events) {
        QJsonObject event = events.at(0).at(1).value<QJsonValue>().toObject();
        event.remove("subscription");
        return event;
    }

    // The names of the session.* events the client got, in order.
    static QStringList NamesOf(const QSignalSpy& events) {
        QStringList names;
        for (const QList<QVariant>& notification : events) {
            names.append(notification[1]
                             .value<QJsonValue>()
                             .toObject()
                             .value("name")
                             .toString());
        }
        return names;
    }

    BackendOptions Options_ = Fast();
    QStringList DisabledIds_;
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    std::unique_ptr<PluginHost> Host_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        // The watcher warns of the paths it cannot watch; a path it has
        // already is no such path. Nothing new to watch is no call: Qt warns
        // of an empty list.
        QTest::failOnWarning(QRegularExpression("cannot watch|list is empty"));
    }

    void cleanup() {
        Client_.reset();
        Host_.reset();
        Server_.reset();
    }

    void AnAddedDirectoryIsLoadedAndItsBackendAnswers() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        const rpc::Result missing =
            Call("commands.run", QJsonObject{{"command", "fixture.echo"}});
        QVERIFY(!missing);
        QCOMPARE(missing.error().Code,
                 static_cast<int>(rpc::EErrorCode::InvalidParams));
        QVERIFY(Add("two", {"fixture.echo"}));
        const rpc::Result reloaded = Call("plugins.reload");
        QCOMPARE(IdsOf(reloaded), (QStringList{"one", "two"}));
        const rpc::Result echo =
            Call("commands.run",
                 QJsonObject{{"command", "fixture.echo"}, {"args", 7}});
        QVERIFY(echo);
        QCOMPARE(*echo, QJsonValue(7));
        QCOMPARE(IdsOf(Call("plugins.list")), (QStringList{"one", "two"}));
    }

    void ARemovedDirectoryEndsItsBackendAndLeavesTheList() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Add("two", {"fixture.echo"}));
        QVERIFY(Start());
        const qint64 pid = PidOf("two");
        QVERIFY(IsAlive(pid));
        QVERIFY(QDir(Root() + "/two").removeRecursively());
        QCOMPARE(IdsOf(Call("plugins.reload")), (QStringList{"one"}));
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(pid), TIMEOUT_MS);
        QVERIFY(Host_->BackendOf("two") == nullptr);
        QVERIFY(Host_->BackendOf("one") != nullptr);
    }

    void AChangedManifestRestartsOnlyThatBackend() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Add("two", {"fixture.echo"}));
        QVERIFY(Start());
        const Backend* const one = Host_->BackendOf("one");
        const qint64 onePid = PidOf("one");
        const qint64 twoPid = PidOf("two");
        QVERIFY(Add("two", {"fixture.echo"}, "2"));
        QVERIFY(Call("plugins.reload"));
        QCOMPARE(Host_->BackendOf("one"), one);
        QCOMPARE(PidOf("one"), onePid);
        QVERIFY(IsAlive(onePid));
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(twoPid), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("two")->IsRunning(),
                                 TIMEOUT_MS);
        QVERIFY(PidOf("two") != twoPid);
        const rpc::Result echo =
            Call("commands.run", QJsonObject{{"command", "fixture.echo"}});
        QVERIFY(echo);
    }

    void ABrokenManifestIsAProblemAndTheOthersRun() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        const qint64 pid = PidOf("one");
        QVERIFY(QDir().mkpath(Root() + "/bad"));
        QFile broken(Root() + "/bad/plugin.json");
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("{ not json");
        broken.close();
        const rpc::Result reloaded = Call("plugins.reload");
        QVERIFY(reloaded);
        QCOMPARE(IdsOf(reloaded), (QStringList{"one"}));
        QCOMPARE(reloaded->toObject().value("problems").toArray().size(), 1);
        QCOMPARE(PidOf("one"), pid);
        const rpc::Result run =
            Call("commands.run", QJsonObject{{"command", "fixture.pid"}});
        QVERIFY(run);
        QCOMPARE(run->toInteger(), pid);
    }

    void AnIdChangeUnloadsTheOldAndLoadsTheNew() {
        QVERIFY(WritePlugin(Root(), "dir", "old", {"fixture.echo"}));
        QVERIFY(Start());
        const qint64 oldPid = PidOf("old");
        QVERIFY(WritePlugin(Root(), "dir", "new", {"fixture.echo"}));
        QCOMPARE(IdsOf(Call("plugins.reload")), (QStringList{"new"}));
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(oldPid), TIMEOUT_MS);
        QVERIFY(Host_->BackendOf("old") == nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("new")->IsRunning(),
                                 TIMEOUT_MS);
        QVERIFY(Call("commands.run", QJsonObject{{"command", "fixture.echo"}}));
    }

    void TheLoserOfAnIdTakesOverWhenTheWinnerIsRemoved() {
        const QString first = Dir_->filePath("first");
        const QString second = Dir_->filePath("second");
        QVERIFY(WritePlugin(first, "dup", "dup", {"fixture.echo"}, "1"));
        QVERIFY(WritePlugin(second, "dup", "dup", {"fixture.echo"}, "2"));
        QVERIFY(Start({first, second}));
        QCOMPARE(Host_->Registry().Find("dup")->Version, "1");
        const qint64 pid = PidOf("dup");
        QVERIFY(QDir(first + "/dup").removeRecursively());
        QCOMPARE(IdsOf(Call("plugins.reload")), (QStringList{"dup"}));
        QCOMPARE(Host_->Registry().Find("dup")->Version, "2");
        QCOMPARE(Host_->Registry().Find("dup")->Directory, second + "/dup");
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(pid), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("dup")->IsRunning(),
                                 TIMEOUT_MS);
    }

    void ARequestInFlightFailsWithBackendUnavailable() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Add("two", {"fixture.hang"}));
        QVERIFY(Start());
        const QFuture<rpc::Result> hanging = Client_->Request(
            "commands.run", QJsonObject{{"command", "fixture.hang"}});
        // The server handles the requests of a connection in order: when this
        // answers, the hanging one has been passed to the backend.
        QVERIFY(Call("plugins.list"));
        QVERIFY(!hanging.isFinished());
        QVERIFY(QDir(Root() + "/two").removeRecursively());
        QVERIFY(Call("plugins.reload"));
        QVERIFY(WaitFor(hanging));
        QVERIFY(!hanging.result());
        QCOMPARE(hanging.result().error().Code, UNAVAILABLE);
        // Nothing is the worse for it: the other backend and the server
        // answer.
        QVERIFY(Call("commands.run", QJsonObject{{"command", "fixture.pid"}}));
        QCOMPARE(IdsOf(Call("plugins.list")), (QStringList{"one"}));
    }

    void TheDisabledSettingIsReadAgainOnReload() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Add("two", {"fixture.echo"}));
        QVERIFY(Start());
        const qint64 pid = PidOf("two");
        DisabledIds_ = {"two"};
        const rpc::Result off = Call("plugins.reload");
        QCOMPARE(IdsOf(off), (QStringList{"one"}));
        QCOMPARE(off->toObject().value("disabled").toArray(),
                 QJsonArray{"two"});
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(pid), TIMEOUT_MS);
        QVERIFY(Host_->BackendOf("two") == nullptr);
        DisabledIds_ = {};
        QCOMPARE(IdsOf(Call("plugins.reload")), (QStringList{"one", "two"}));
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("two")->IsRunning(),
                                 TIMEOUT_MS);
    }

    void ABackendThatGaveUpGetsANewTryOnReload() {
        // The script keeps its size and time: the plugin is not changed, but
        // for the file `nogo` that makes the backend fail.
        const QString directory = Root() + "/gu";
        QVERIFY(QDir().mkpath(directory));
        QFile script(directory + "/backend");
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral("#!/bin/sh\n[ -e nogo ] && exit 3\n"
                                    "exec %1\n")
                         .arg(FIXTURE_BACKEND_PATH)
                         .toUtf8());
        script.close();
        QVERIFY(script.setPermissions(QFileDevice::ReadOwner |
                                      QFileDevice::WriteOwner |
                                      QFileDevice::ExeOwner));
        QFile nogo(directory + "/nogo");
        QVERIFY(nogo.open(QIODevice::WriteOnly));
        nogo.close();
        QVERIFY(WritePlugin(Root(), "gu", "gu", {"fixture.echo"}));
        Options_.MaxRestarts = 0;
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: gave up on the backend of gu: exited "
                             "with code 3; it is not restarted");
        QVERIFY(Start());
        // It gave up: it does not run and is not started again by itself.
        QTRY_VERIFY_WITH_TIMEOUT(!Host_->BackendOf("gu")->IsRunning(),
                                 TIMEOUT_MS);
        QVERIFY(QFile::remove(directory + "/nogo"));
        QVERIFY(Call("plugins.reload"));
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("gu")->IsRunning(),
                                 TIMEOUT_MS);
    }

    void AReloadedAdapterIsAnnounced() {
        QVERIFY(Start());
        QSignalSpy events(Client_.get(), &RpcClient::NotificationReceived);
        QVERIFY(Call("bus.subscribe", QJsonObject{{"pattern", "session.*"}}));
        QVERIFY(WritePlugin(Root(), "one", "one", {"fixture.echo"}, "1", true,
                            {"claude"}));
        QVERIFY(Call("plugins.reload"));
        QTRY_COMPARE_WITH_TIMEOUT(events.count(), 1, TIMEOUT_MS);
        QCOMPARE(
            FirstEvent(events),
            (QJsonObject{
                {"name", "session.adapterStarted"},
                {"payload", QJsonObject{{"plugin", "one"},
                                        {"agents", QJsonArray{"claude"}}}}}));
    }

    void AnAgentThatMovesToARunningPluginIsAnnounced() {
        // "a" owns claude and "b" lost it; when "a" goes, "b" runs on.
        QVERIFY(WritePlugin(Root(), "a", "a", {"fixture.echo"}, "1", true,
                            {"claude"}));
        QVERIFY(WritePlugin(Root(), "b", "b", {"fixture.pid"}, "1", true,
                            {"claude"}));
        QVERIFY(Start());
        const qint64 pid = PidOf("b");
        QSignalSpy events(Client_.get(), &RpcClient::NotificationReceived);
        QVERIFY(Call("bus.subscribe", QJsonObject{{"pattern", "session.*"}}));
        QVERIFY(QDir(Root() + "/a").removeRecursively());
        QVERIFY(Call("plugins.reload"));
        // The barrier: what the reload published came before its answer.
        QVERIFY(Call("plugins.list"));
        QCOMPARE(PidOf("b"), pid);
        QTRY_COMPARE_WITH_TIMEOUT(events.count(), 1, TIMEOUT_MS);
        QCOMPARE(
            FirstEvent(events),
            (QJsonObject{
                {"name", "session.adapterStarted"},
                {"payload", QJsonObject{{"plugin", "b"},
                                        {"agents", QJsonArray{"claude"}}}}}));
    }

    void AnAgentWithoutAPluginAnymoreIsAnnounced() {
        QVERIFY(WritePlugin(Root(), "a", "a", {"fixture.echo"}, "1", true,
                            {"claude"}));
        QVERIFY(Start());
        QSignalSpy events(Client_.get(), &RpcClient::NotificationReceived);
        QVERIFY(Call("bus.subscribe", QJsonObject{{"pattern", "session.*"}}));
        QVERIFY(QDir(Root() + "/a").removeRecursively());
        QVERIFY(Call("plugins.reload"));
        QVERIFY(Call("plugins.list"));
        QTRY_COMPARE_WITH_TIMEOUT(events.count(), 1, TIMEOUT_MS);
        QCOMPARE(
            FirstEvent(events),
            (QJsonObject{
                {"name", "session.adapterStarted"},
                {"payload", QJsonObject{{"plugin", ""},
                                        {"agents", QJsonArray{"claude"}}}}}));
        QCOMPARE(NamesOf(events), (QStringList{"session.adapterStarted"}));
    }

    void AnUnchangedRescanPublishesNothing() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        QSignalSpy events(Client_.get(), &RpcClient::NotificationReceived);
        QVERIFY(Call("bus.subscribe", QJsonObject{{"pattern", "plugins.*"}}));
        QVERIFY(Call("plugins.reload"));
        // The barrier: a change after the rescan; its answer comes after what
        // the rescan would have published, on the same connection.
        QVERIFY(Add("two", {"fixture.echo"}));
        QVERIFY(Call("plugins.reload"));
        QTRY_VERIFY_WITH_TIMEOUT(events.count() >= 1, TIMEOUT_MS);
        QCOMPARE(events.count(), 1);
        const QJsonObject event =
            events.at(0).at(1).value<QJsonValue>().toObject();
        QCOMPARE(event.value("name").toString(), "plugins.changed");
    }

    // PluginDirectoryWatcher: the same host, reloaded by the disk. The barrier
    // is the Reloaded signal of the watcher.
    void ASaveByRenameReloads() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        PluginDirectoryWatcher watcher(*Host_, {Root()});
        const QString directory = Root() + "/one";
        // As an editor saves: a new file renamed over plugin.json.
        const QString staging = Dir_->filePath("staging");
        QVERIFY(WritePlugin(staging, "one", "one", {"fixture.pid"}, "2"));
        std::error_code error;
        std::filesystem::rename((staging + "/one/plugin.json").toStdString(),
                                (directory + "/plugin.json").toStdString(),
                                error);
        QVERIFY(!error);
        QTRY_COMPARE_WITH_TIMEOUT(Host_->Registry().Find("one")->Version, "2",
                                  TIMEOUT_MS);
    }

    void ADirectoryMadeAgainIsLoaded() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        PluginDirectoryWatcher watcher(*Host_, {Root()});
        QVERIFY(QDir(Root() + "/one").removeRecursively());
        QTRY_VERIFY_WITH_TIMEOUT(Host_->Registry().Find("one") == nullptr,
                                 TIMEOUT_MS);
        // Made again after the reload: the root is watched still.
        QVERIFY(Add("one", {"fixture.pid"}));
        QTRY_VERIFY_WITH_TIMEOUT(Host_->Registry().Find("one") != nullptr &&
                                     Host_->BackendOf("one") != nullptr &&
                                     Host_->BackendOf("one")->IsRunning(),
                                 TIMEOUT_MS);
    }

    void ABurstOfEventsIsOneReload() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        PluginDirectoryWatcher watcher(*Host_, {Root()});
        QSignalSpy reloaded(&watcher, &PluginDirectoryWatcher::Reloaded);
        for (int version = 2; version <= 21; ++version) {
            QVERIFY(Add("one", {"fixture.pid"}, QString::number(version)));
        }
        QTRY_COMPARE_WITH_TIMEOUT(Host_->Registry().Find("one")->Version, "21",
                                  TIMEOUT_MS);
        QCOMPARE(reloaded.count(), 1);
        // The barrier: one more change, one more reload; a reload that
        // causes a reload would show as a third.
        QVERIFY(Add("one", {"fixture.pid"}, "22"));
        QTRY_COMPARE_WITH_TIMEOUT(Host_->Registry().Find("one")->Version, "22",
                                  TIMEOUT_MS);
        QCOMPARE(reloaded.count(), 2);
    }

    void TheUserDirectoryCreatedLaterIsWatched() {
        // Neither the user's directory nor the one above it is there.
        const QString user = Dir_->filePath("config/plugins");
        QVERIFY(QDir(Root()).mkpath("."));
        QVERIFY(Start({Root(), user}));
        PluginDirectoryWatcher watcher(*Host_, {Root(), user});
        QSignalSpy reloaded(&watcher, &PluginDirectoryWatcher::Reloaded);
        QVERIFY(QDir().mkpath(user));
        // The directory is a reload of its own; the plugin written after it
        // is an event only the new watch sees.
        QVERIFY(reloaded.count() > 0 || reloaded.wait(TIMEOUT_MS));
        QVERIFY(WritePlugin(user, "late", "late", {"fixture.pid"}));
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("late") != nullptr &&
                                     Host_->BackendOf("late")->IsRunning(),
                                 TIMEOUT_MS);
    }

    void ASiblingWriteWhileTheRootIsMissingIsNoReload() {
        // Only the directory above the missing one is watched; roostd's own
        // files are written there.
        const QString config = Dir_->filePath("config");
        const QString user = config + "/plugins";
        QVERIFY(QDir().mkpath(config));
        QVERIFY(Start({user}));
        PluginDirectoryWatcher watcher(*Host_, {user}, 1ms);
        QSignalSpy reloaded(&watcher, &PluginDirectoryWatcher::Reloaded);
        // The barrier for a write: a second watcher of the same directory has
        // been told of it.
        QFileSystemWatcher witness;
        QVERIFY(witness.addPath(config));
        QSignalSpy told(&witness, &QFileSystemWatcher::directoryChanged);
        for (int i = 0; i < 3; ++i) {
            QSaveFile file(config + "/sessions.json");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray::number(i));
            QVERIFY(file.commit());
            // Each write is told to the witness before the next; the loop of
            // the wait runs the watcher meanwhile.
            QVERIFY(told.count() > i || told.wait(TIMEOUT_MS));
        }
        // The root appears with a plugin in it, in one step.
        const QString staging = Dir_->filePath("staging");
        QVERIFY(WritePlugin(staging, "late", "late", {"fixture.pid"}));
        std::error_code error;
        std::filesystem::rename(staging.toStdString(), user.toStdString(),
                                error);
        QVERIFY(!error);
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("late") != nullptr &&
                                     Host_->BackendOf("late")->IsRunning(),
                                 TIMEOUT_MS);
        // The one reload is the root's, none is for the writes.
        QCOMPARE(reloaded.count(), 1);
    }

    void ABackendBinaryReplacedRestartsIt() {
        QVERIFY(Add("one", {"fixture.pid"}));
        QVERIFY(Start());
        PluginDirectoryWatcher watcher(*Host_, {Root()});
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("one")->IsRunning(),
                                 TIMEOUT_MS);
        const qint64 pid = PidOf("one");
        // A build writes the binary beside it and moves it over.
        const QString binary = Root() + "/one/backend";
        QVERIFY(QFile::copy(FIXTURE_BACKEND_PATH, binary + ".new"));
        // A copy may keep the time of the original, as the fingerprint of a
        // build's file is its size and time.
        QFile written(binary + ".new");
        QVERIFY(written.open(QIODevice::ReadWrite));
        QVERIFY(written.setFileTime(QDateTime::currentDateTime(),
                                    QFileDevice::FileModificationTime));
        written.close();
        std::error_code error;
        std::filesystem::rename(binary.toStdString() + ".new",
                                binary.toStdString(), error);
        QVERIFY(!error);
        QTRY_VERIFY_WITH_TIMEOUT(Host_->BackendOf("one") != nullptr &&
                                     Host_->BackendOf("one")->IsRunning() &&
                                     PidOf("one") != pid,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!IsAlive(pid), TIMEOUT_MS);
    }
};

// The real roostd: the keymap is published again when a reload changes the
// plugins that supply keys.
class PluginsReloadKeymapTest : public QObject {
    Q_OBJECT

private slots:
    void KeymapChangedFollowsAPluginWithKeys() {
        roost::testing::RoostdProcess daemon;
        QVERIFY(daemon.IsValid());
        const auto keyed = [&](const QString& id, const QString& key) {
            const QDir directory(daemon.PluginsPath() + u'/' + id);
            QFile file(directory.filePath("plugin.json"));
            const QJsonObject manifest{
                {"id", id},
                {"version", "1"},
                {"api", PLUGIN_API},
                {"contributes",
                 QJsonObject{
                     {"commands", QJsonArray{QJsonObject{{"id", id + ".go"},
                                                         {"title", "go"}}}},
                     {"keybindings",
                      QJsonArray{QJsonObject{{"command", id + ".go"},
                                             {"key", key}}}}}}};
            return directory.mkpath(".") && file.open(QIODevice::WriteOnly) &&
                   file.write(QJsonDocument(manifest).toJson()) > 0;
        };
        QVERIFY(keyed("alpha", "Ctrl+Alt+A"));
        QVERIFY(daemon.Start(ROOSTD_PATH));
        RpcClient client;
        QFuture<rpc::Result> hello = client.Connect(daemon.SocketPath());
        QVERIFY(WaitFor(hello) && hello.result());
        QSignalSpy events(&client, &RpcClient::NotificationReceived);
        const auto call = [&](const QString& method, const QJsonObject& p) {
            const QFuture<rpc::Result> future = client.Request(method, p);
            return WaitFor(future) ? future.result()
                                   : rpc::Result(std::unexpected(rpc::Error{}));
        };
        QVERIFY(call("bus.subscribe", {{"pattern", "keymap.*"}}));
        // keymap.changed goes to the platforms a connection asked for.
        QVERIFY(call("keymap.get", {{"platform", "linux"}}));
        QVERIFY(keyed("beta", "Ctrl+Alt+B"));
        QVERIFY(call("plugins.reload", {}));
        const auto hasBeta = [&] {
            for (const QList<QVariant>& notification : events) {
                const QJsonObject event =
                    notification[1].value<QJsonValue>().toObject();
                if (event.value("name") != "keymap.changed") {
                    continue;
                }
                for (const QJsonValue& binding : event.value("payload")
                                                     .toObject()
                                                     .value("bindings")
                                                     .toArray()) {
                    if (binding.toObject().value("command") == "beta.go") {
                        return true;
                    }
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasBeta(), TIMEOUT_MS);

        // A plugin without keys changes the plugins but not the table: no
        // keymap.changed. Removing beta takes its keys away.
        const auto changes = [&] {
            qsizetype count = 0;
            for (const QList<QVariant>& notification : events) {
                count += notification[1].value<QJsonValue>().toObject().value(
                             "name") == "keymap.changed";
            }
            return count;
        };
        const qsizetype before = changes();
        const QDir plain(daemon.PluginsPath() + "/plain");
        QVERIFY(plain.mkpath("."));
        QFile plainFile(plain.filePath("plugin.json"));
        QVERIFY(plainFile.open(QIODevice::WriteOnly));
        plainFile.write(QJsonDocument(QJsonObject{{"id", "plain"},
                                                  {"version", "1"},
                                                  {"api", PLUGIN_API}})
                            .toJson());
        plainFile.close();
        QVERIFY(call("plugins.reload", {}));
        QVERIFY(QDir(daemon.PluginsPath() + "/beta").removeRecursively());
        QVERIFY(call("plugins.reload", {}));
        const auto lastHasBeta = [&] {
            for (qsizetype i = events.count() - 1; i >= 0; --i) {
                const QJsonObject event =
                    events.at(i).at(1).value<QJsonValue>().toObject();
                if (event.value("name") != "keymap.changed") {
                    continue;
                }
                for (const QJsonValue& binding : event.value("payload")
                                                     .toObject()
                                                     .value("bindings")
                                                     .toArray()) {
                    if (binding.toObject().value("command") == "beta.go") {
                        return true;
                    }
                }
                return false;
            }
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(!lastHasBeta(), TIMEOUT_MS);
        // Only the removal published: the plain plugin did not.
        QCOMPARE(changes(), before + 1);
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    int status = 0;
    {
        PluginsReloadTest test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        PluginsReloadKeymapTest test;
        status |= QTest::qExec(&test, argc, argv);
    }
    return status;
}

#include "plugins_reload_test.moc"
