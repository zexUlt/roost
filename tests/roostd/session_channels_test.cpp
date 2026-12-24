// Session channels (design.md §4) end to end: a real RpcClient opens channels
// over the socket of a real Server on sessions of fake_tui, which the warm
// pool runs in a PTY, and the attach commands come from an adapter served by
// a plugin backend.

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <signal.h>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "core/version.hpp"
#include "core/vt_terminal.hpp"
#include "roostd/backend.hpp"
#include "roostd/manifest.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"
#include "roostd/session_channels.hpp"

using namespace roost;
using namespace std::chrono_literals;

namespace {

constexpr int TIMEOUT_MS = 10000;
// How long a test waits to see that something does not happen.
constexpr int NOTHING_HAPPENS_MS = 300;
// How long the adapter sits on the attach command of session "slow".
constexpr int SLOW_ATTACH_MS = 1000;
// Prints 3000 lines in six bursts, so that a second window can open the
// session while the output goes on, then "done", and waits.
constexpr const char* STREAM_SCRIPT =
    "i=0; while [ $i -lt 3000 ]; do echo line$i; i=$((i+1)); "
    "if [ $((i % 500)) -eq 0 ]; then sleep 0.05; fi; done; "
    "echo done; exec sleep 60";
constexpr int INVALID_PARAMS = static_cast<int>(rpc::EErrorCode::InvalidParams);
constexpr int INTERNAL_ERROR = static_cast<int>(rpc::EErrorCode::InternalError);

template <typename TValue>
bool WaitFor(const QFuture<TValue>& future) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<TValue> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

// The error to show when a result is missing. QVERIFY2 computes its message
// before the check, so it must not call error() on a value.
QString Why(const rpc::Result& result) {
    return result ? QString() : result.error().Message;
}

template <typename TValue>
QString WhyNot(const std::expected<TValue, QString>& expected) {
    return expected ? QString() : expected.error();
}

QJsonObject Result(const QJsonValue& value) { return {{"result", value}}; }

WarmSessionKey Key(const QString& session) {
    return WarmSessionKey{.Agent = "fake", .Session = session};
}

// The screen of the terminal a snapshot of the daemon's session makes.
QByteArray DaemonDump(SessionChannels& channels, const QString& session) {
    const WarmSession* warm = channels.Pool().Find(Key(session));
    if (warm == nullptr) {
        return "no warm session";
    }
    const auto snapshot = warm->Snapshot();
    if (!snapshot) {
        return "snapshot: " + snapshot.error().toUtf8();
    }
    const auto terminal = VtTerminal::FromSnapshot(*snapshot);
    if (!terminal) {
        return "restore: " + terminal.error().toUtf8();
    }
    return terminal->Dump().value_or("dump failed");
}

// A window: a client with a terminal for each channel, restored from the
// snapshot and fed the output, silent. Log has everything that arrived, in
// the order it did, the answers to session.open included.
class Window {
public:
    Window() {
        QObject::connect(
            &Rpc, &RpcClient::SnapshotReceived, &Rpc,
            [this](std::uint32_t channel, const QByteArray& bytes) {
                Log << QString("snapshot %1").arg(channel);
                auto terminal = VtTerminal::FromSnapshot(bytes);
                if (!terminal) {
                    Log << "bad snapshot: " + terminal.error();
                    return;
                }
                Terminals_.insert_or_assign(channel, std::move(*terminal));
            });
        QObject::connect(
            &Rpc, &RpcClient::OutputReceived, &Rpc,
            [this](std::uint32_t channel, const QByteArray& bytes) {
                Log << QString("output %1").arg(channel);
                const auto it = Terminals_.find(channel);
                if (it == Terminals_.end()) {
                    Log << QString("output %1 without a snapshot").arg(channel);
                    return;
                }
                it->second.Write(bytes);
            });
        QObject::connect(
            &Rpc, &RpcClient::NotificationReceived, &Rpc,
            [this](const QString& method, const QJsonValue& params) {
                const QJsonObject object = params.toObject();
                Log << QString("%1 %2 %3")
                           .arg(method)
                           .arg(object.value("channel").toInt())
                           .arg(object.value("reason").toString());
                if (method == "session.closed") {
                    Closed.append(object);
                }
            });
    }

    bool Connect(const QString& path) {
        const QFuture<rpc::Result> hello = Rpc.Connect(path);
        return WaitFor(hello) && hello.result();
    }

    rpc::Result Call(const QString& method,
                     const QJsonValue& params = QJsonObject{}) {
        const QFuture<rpc::Result> answer = Rpc.Request(method, params);
        if (!WaitFor(answer)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return answer.result();
    }

    // session.open, with its answer in Log; the channel it opened, or 0.
    std::uint32_t Open(const QString& session,
                       const QJsonObject& size = QJsonObject{}) {
        QJsonObject params{{"agent", "fake"}, {"session", session}};
        for (auto it = size.begin(); it != size.end(); ++it) {
            params.insert(it.key(), it.value());
        }
        const rpc::Result opened = OpenWith(params);
        LastOpen = opened;
        return opened ? static_cast<std::uint32_t>(
                            opened->toObject().value("channel").toInt())
                      : 0;
    }

    // No continuation context: the answer is logged from inside the
    // dispatch, in the order of the frames.
    rpc::Result OpenWith(const QJsonValue& params) {
        QFuture<rpc::Result> answer =
            Rpc.Request("session.open", params)
                .then(QtFuture::Launch::Sync, [this](const rpc::Result& r) {
                    Log << (r ? QString("answer %1")
                                    .arg(r->toObject().value("channel").toInt())
                              : QString("error %1").arg(r.error().Code));
                    return r;
                });
        if (!WaitFor(answer)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return answer.result();
    }

    // The window's screen of the channel.
    QByteArray Dump(std::uint32_t channel) const {
        const auto it = Terminals_.find(channel);
        if (it == Terminals_.end()) {
            return "no terminal";
        }
        return it->second.Dump().value_or("dump failed");
    }

    bool WaitDump(std::uint32_t channel, const QByteArray& text) const {
        return QTest::qWaitFor([&] { return Dump(channel).contains(text); },
                               TIMEOUT_MS);
    }

    bool Resized(std::uint32_t channel, quint16 columns, quint16 rows) {
        const auto it = Terminals_.find(channel);
        return it != Terminals_.end() && it->second.Resize(columns, rows);
    }

    // The window stops taking bytes off its socket and reports none: its
    // connection backs up like that of a window stuck on a breakpoint.
    void StopReading() {
        auto* socket = Rpc.findChild<QLocalSocket*>();
        socket->setReadBufferSize(1024);
        socket->blockSignals(true);
    }

    void ResumeReading() {
        auto* socket = Rpc.findChild<QLocalSocket*>();
        socket->setReadBufferSize(0);
        socket->blockSignals(false);
        QMetaObject::invokeMethod(socket, "readyRead");
    }

    RpcClient Rpc;
    QStringList Log;
    QList<QJsonObject> Closed;
    rpc::Result LastOpen = QJsonValue();

private:
    std::map<std::uint32_t, VtTerminal> Terminals_;
};

}  // namespace

class SessionChannelsTest : public QObject {
    Q_OBJECT

private:
    QString PluginsPath() const { return Dir_->filePath("plugins"); }
    QString SocketPath() const { return Dir_->filePath("roostd.sock"); }

    // A plugin that serves the agents "fake" and "other"; sessions s1, s2 and
    // s3 of "fake" and s1 of "other" attach to fake_tui, stream to a shell
    // loop, and null, broken and missing do not attach.
    // Output without end, as fast as the program can write it.
    static QJsonObject FloodCommand() {
        return QJsonObject{{"program", "/bin/sh"},
                           {"args", QJsonArray{"-c", "exec yes"}}};
    }

    bool WritePlugin() {
        const QDir directory(PluginsPath() + "/one");
        if (!directory.mkpath(".") ||
            !QFile::link(FIXTURE_BACKEND_PATH, directory.filePath("backend"))) {
            return false;
        }
        const QJsonObject manifest{
            {"id", "one"},
            {"version", "1"},
            {"api", PLUGIN_API},
            {"backend", QJsonObject{{"command", QJsonArray{"backend"}}}},
            {"contributes",
             QJsonObject{
                 {"agents",
                  QJsonArray{QJsonObject{{"id", "fake"},
                                         {"capabilities",
                                          QJsonArray{"nativeTuiAttach"}}},
                             QJsonObject{{"id", "other"},
                                         {"capabilities",
                                          QJsonArray{"nativeTuiAttach"}}}}}}},
        };
        QFile file(directory.filePath("plugin.json"));
        if (!file.open(QIODevice::WriteOnly)) {
            return false;
        }
        file.write(QJsonDocument(manifest).toJson());
        file.close();

        const QJsonObject fakeTui =
            Result(QJsonObject{{"program", FAKE_TUI_PATH}});
        const QJsonObject answers{
            {"agent.attachCommand",
             QJsonObject{
                 {"fake/s1", fakeTui},
                 {"fake/s2", fakeTui},
                 {"fake/s3", fakeTui},
                 {"fake/slow",
                  QJsonObject{
                      {"result", QJsonObject{{"program", FAKE_TUI_PATH}}},
                      {"delayMs", SLOW_ATTACH_MS}}},
                 {"other/s1", fakeTui},
                 {"fake/stream",
                  Result(
                      QJsonObject{{"program", "/bin/sh"},
                                  {"args", QJsonArray{"-c", STREAM_SCRIPT}}})},
                 {"fake/flood", Result(FloodCommand())},
                 {"fake/flood2", Result(FloodCommand())},
                 {"fake/null", Result(QJsonValue())},
                 {"fake/broken",
                  QJsonObject{{"error", QJsonObject{{"code", 5},
                                                    {"message", "no way"}}}}},
                 {"fake/missing",
                  Result(QJsonObject{{"program", "/nonexistent/roost-agent"}})},
             }}};
        QFile agents(directory.filePath("agent.json"));
        if (!agents.open(QIODevice::WriteOnly)) {
            return false;
        }
        agents.write(QJsonDocument(answers).toJson());
        return true;
    }

    bool Start(WarmPoolOptions options = {}) {
        if (!WritePlugin()) {
            return false;
        }
        Server_ = std::make_unique<Server>();
        if (!Server_->Listen(SocketPath())) {
            return false;
        }
        Host_ = std::make_unique<PluginHost>(
            *Server_, BackendOptions{.FirstRestartDelay = 10ms,
                                     .MaxRestartDelay = 10ms,
                                     .MaxRestarts = 5,
                                     .StableRun = 60s,
                                     .StopTimeout = 1s});
        Host_->Load({PluginsPath()});
        Channels_ =
            std::make_unique<SessionChannels>(*Server_, *Host_, options);
        // Never the passwd shell of the real account: the test sets its own.
        PasswdShell_.clear();
        Channels_->SetPasswdShell([this] { return PasswdShell_; });
        return true;
    }

    // A greeted window.
    Window* Connect() {
        auto window = std::make_unique<Window>();
        if (!window->Connect(SocketPath())) {
            return nullptr;
        }
        Windows_.push_back(std::move(window));
        return Windows_.back().get();
    }

    // sessions.warm as "agent/id", most recently viewed first.
    static QStringList WarmList(Window& window) {
        QStringList keys;
        const rpc::Result warm = window.Call("sessions.warm");
        if (!warm) {
            return keys;
        }
        for (const QJsonValue session :
             warm->toObject().value("sessions").toArray()) {
            keys << session.toObject().value("agent").toString() + u'/' +
                        session.toObject().value("id").toString();
        }
        return keys;
    }

    // A second plugin, with the agent "foreign" whose session s1 attaches to
    // fake_tui; before Start.
    bool WriteForeignPlugin() {
        const QDir directory(PluginsPath() + "/two");
        if (!directory.mkpath(".") ||
            !QFile::link(FIXTURE_BACKEND_PATH, directory.filePath("backend"))) {
            return false;
        }
        const QJsonObject manifest{
            {"id", "two"},
            {"version", "1"},
            {"api", PLUGIN_API},
            {"backend", QJsonObject{{"command", QJsonArray{"backend"}}}},
            {"contributes",
             QJsonObject{{"agents", QJsonArray{QJsonObject{
                                        {"id", "foreign"},
                                        {"capabilities",
                                         QJsonArray{"nativeTuiAttach"}}}}}}},
        };
        QFile file(directory.filePath("plugin.json"));
        if (!file.open(QIODevice::WriteOnly)) {
            return false;
        }
        file.write(QJsonDocument(manifest).toJson());
        file.close();
        QFile agents(directory.filePath("agent.json"));
        if (!agents.open(QIODevice::WriteOnly)) {
            return false;
        }
        agents.write(
            QJsonDocument(
                QJsonObject{{"agent.attachCommand",
                             QJsonObject{{"foreign/s1",
                                          Result(QJsonObject{
                                              {"program", FAKE_TUI_PATH}})}}}})
                .toJson());
        return true;
    }

    // What the screen of the daemon's session shows, for QTRY.
    bool DaemonShows(const QString& session, const QByteArray& text) {
        return DaemonDump(*Channels_, session).contains(text);
    }

    // A warm session s1 of fake_tui with bracketed paste on, as an agent's
    // TUI has once it is ready: p turns it on and starts line 9.
    bool OpenReadyForPaste(Window* window, const QString& session = "s1") {
        const std::uint32_t channel = window->Open(session);
        if (channel == 0 || !window->WaitDump(channel, "answers da1=1 cpr=1")) {
            return false;
        }
        window->Rpc.SendInput(channel, "p");
        return QTest::qWaitFor([&] { return DaemonShows(session, "raw "); },
                               TIMEOUT_MS);
    }

    static QJsonObject SendParams(const QString& session,
                                  const QJsonValue& paste,
                                  const QJsonValue& keys = QJsonValue()) {
        QJsonObject params{{"agent", "fake"}, {"session", session}};
        if (!paste.isUndefined() && !paste.isNull()) {
            params.insert("paste", paste);
        }
        if (!keys.isUndefined() && !keys.isNull()) {
            params.insert("keys", keys);
        }
        return params;
    }

    // What the backend of plugin one got for a request of its own, once roostd
    // has answered; empty if it never does.
    QJsonObject BackendAnswerTo(int id) {
        QJsonObject answer;
        const bool found = QTest::qWaitFor(
            [&] {
                const rpc::Result received = RunInBackend("fixture.received");
                for (const QJsonValue& message :
                     received ? received->toArray() : QJsonArray()) {
                    if (message.toObject().value("id").toInt(-1) == id &&
                        !message.toObject().contains("method")) {
                        answer = message.toObject();
                    }
                }
                return !answer.isEmpty();
            },
            TIMEOUT_MS);
        return found ? answer : QJsonObject();
    }

    rpc::Result RunInBackend(const QString& command,
                             const QJsonValue& args = QJsonValue::Undefined,
                             const QString& plugin = "one") {
        QJsonObject params{{"command", command}};
        if (!args.isUndefined()) {
            params.insert("args", args);
        }
        const QFuture<rpc::Result> future =
            Host_->BackendOf(plugin)->Request("commands.run", params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // The backend of plugin one asks roostd for session.send under this id.
    rpc::Result BackendSends(int id, const QJsonObject& params) {
        return RunInBackend("fixture.notify",
                            QJsonArray{QJsonObject{{"jsonrpc", "2.0"},
                                                   {"id", id},
                                                   {"method", "session.send"},
                                                   {"params", params}}});
    }

    QString PasswdShell_;
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    std::unique_ptr<PluginHost> Host_;
    std::unique_ptr<SessionChannels> Channels_;
    std::vector<std::unique_ptr<Window>> Windows_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void cleanup() {
        Windows_.clear();
        Channels_.reset();
        Host_.reset();
        Server_.reset();
    }

    void TheAnswerComesBeforeTheSnapshotAndTheSnapshotBeforeTheOutput() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY2(channel == 1, qPrintable(Why(window->LastOpen)));
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));
        QVERIFY2(window->Log.size() >= 3, qPrintable(window->Log.join('\n')));
        QCOMPARE(window->Log.at(0), QString("answer 1"));
        QCOMPARE(window->Log.at(1), QString("snapshot 1"));
        for (qsizetype i = 2; i < window->Log.size(); ++i) {
            QCOMPARE(window->Log.at(i), QString("output 1"));
        }
        QCOMPARE(Channels_->ChannelCount(), 1);
        QCOMPARE(Channels_->Pool().Count(), 1);
    }

    void AWarmSessionAnswersBeforeItsSnapshotToo() {
        QVERIFY(Start());
        Window* first = Connect();
        Window* second = Connect();
        QVERIFY(first && second);
        const std::uint32_t channel = first->Open("s1");
        QVERIFY(channel);
        QVERIFY(first->WaitDump(channel, "answers da1=1 cpr=1"));
        QVERIFY(second->Open("s1"));
        QVERIFY(second->WaitDump(1, "answers da1=1 cpr=1"));
        QCOMPARE(second->Log.at(0), QString("answer 1"));
        QCOMPARE(second->Log.at(1), QString("snapshot 1"));
    }

    void TheWindowFollowsTheSessionThroughTheChannel() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY2(channel, qPrintable(Why(window->LastOpen)));
        // The key must come in a read of its own, after the first answers.
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));
        window->Rpc.SendInput(channel, "q");
        QVERIFY2(window->WaitDump(channel, "answers da1=2 cpr=2"),
                 window->Dump(channel).constData());
        window->Rpc.SendInput(channel, "z");
        QVERIFY2(window->WaitDump(channel, "input z total=1"),
                 window->Dump(channel).constData());
        QCOMPARE(window->Dump(channel), DaemonDump(*Channels_, "s1"));
    }

    void OpeningAWarmSessionAgainGivesAnotherChannelOfTheSameProgram() {
        QVERIFY(Start());
        Window* first = Connect();
        Window* second = Connect();
        QVERIFY(first && second);
        const std::uint32_t one = first->Open("s1");
        QVERIFY(one);
        QVERIFY(first->WaitDump(one, "answers da1=1 cpr=1"));
        const qint64 pid = Channels_->Pool().Find(Key("s1"))->ProcessId();

        // On the same connection the number goes on.
        QCOMPARE(first->Open("s1"), 2U);
        const std::uint32_t other = second->Open("s1");
        QVERIFY2(other, qPrintable(Why(second->LastOpen)));
        QCOMPARE(Channels_->ChannelCount(), 3);
        QCOMPARE(Channels_->Pool().Count(), 1);
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->ProcessId(), pid);
        QVERIFY(second->WaitDump(other, "answers da1=1 cpr=1"));
        QCOMPARE(second->Dump(other), DaemonDump(*Channels_, "s1"));
        QCOMPARE(first->Dump(2), DaemonDump(*Channels_, "s1"));

        // All of its channels see what the program does.
        second->Rpc.SendInput(other, "q");
        QVERIFY(first->WaitDump(one, "answers da1=2 cpr=2"));
        QVERIFY(first->WaitDump(2, "answers da1=2 cpr=2"));
        QVERIFY(second->WaitDump(other, "answers da1=2 cpr=2"));
    }

    void TheSessionIsOpenedAtTheSizeAsked() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel =
            window->Open("s1", {{"columns", 100}, {"rows", 30}});
        QVERIFY2(channel, qPrintable(Why(window->LastOpen)));
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(),
                 (PtySize{.Columns = 100, .Rows = 30}));
        QVERIFY(window->WaitDump(channel, "size 100x30"));

        const std::uint32_t usual = window->Open("s2");
        QVERIFY(usual);
        QCOMPARE(Channels_->Pool().Find(Key("s2"))->Size(), PtySize{});

        // A warm session is resized to a size that is asked, and left alone
        // when none is.
        QVERIFY(window->Open("s1"));
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(),
                 (PtySize{.Columns = 100, .Rows = 30}));
        QVERIFY(window->Open("s1", {{"columns", 90}, {"rows", 20}}));
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(),
                 (PtySize{.Columns = 90, .Rows = 20}));
    }

    void ResizeReachesTheProgram() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        QVERIFY(window->WaitDump(channel, "size 80x24"));

        const rpc::Result resized =
            window->Call("session.resize",
                         QJsonObject{{"channel", static_cast<int>(channel)},
                                     {"columns", 100},
                                     {"rows", 30}});
        QVERIFY2(resized, qPrintable(Why(resized)));
        QCOMPARE(*resized, QJsonValue());
        QVERIFY(window->Resized(channel, 100, 30));
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(),
                 (PtySize{.Columns = 100, .Rows = 30}));
        QVERIFY2(window->WaitDump(channel, "size 100x30"),
                 window->Dump(channel).constData());
    }

    void ABadResizeIsInvalidParams_data() {
        QTest::addColumn<QJsonObject>("params");
        QTest::newRow("unknown channel")
            << QJsonObject{{"channel", 99}, {"columns", 90}, {"rows", 20}};
        QTest::newRow("channel zero")
            << QJsonObject{{"channel", 0}, {"columns", 90}, {"rows", 20}};
        QTest::newRow("no channel")
            << QJsonObject{{"columns", 90}, {"rows", 20}};
        QTest::newRow("channel as string")
            << QJsonObject{{"channel", "1"}, {"columns", 90}, {"rows", 20}};
        QTest::newRow("no columns")
            << QJsonObject{{"channel", 1}, {"rows", 20}};
        QTest::newRow("no rows")
            << QJsonObject{{"channel", 1}, {"columns", 90}};
        QTest::newRow("zero columns")
            << QJsonObject{{"channel", 1}, {"columns", 0}, {"rows", 20}};
        QTest::newRow("zero rows")
            << QJsonObject{{"channel", 1}, {"columns", 90}, {"rows", 0}};
        QTest::newRow("too many columns")
            << QJsonObject{{"channel", 1}, {"columns", 2001}, {"rows", 20}};
        QTest::newRow("too many rows")
            << QJsonObject{{"channel", 1}, {"columns", 90}, {"rows", 2001}};
        QTest::newRow("fractional rows")
            << QJsonObject{{"channel", 1}, {"columns", 90}, {"rows", 20.5}};
        QTest::newRow("columns as string")
            << QJsonObject{{"channel", 1}, {"columns", "90"}, {"rows", 20}};
    }

    void ABadResizeIsInvalidParams() {
        QFETCH(QJsonObject, params);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        QCOMPARE(window->Open("s1"), 1U);
        const rpc::Result resized = window->Call("session.resize", params);
        QVERIFY(!resized);
        QCOMPARE(resized.error().Code, INVALID_PARAMS);
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(), PtySize{});
    }

    void ClosingAChannelLeavesTheSessionWarm() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));

        const rpc::Result closed =
            window->Call("session.close",
                         QJsonObject{{"channel", static_cast<int>(channel)}});
        QVERIFY2(closed, qPrintable(Why(closed)));
        QCOMPARE(*closed, QJsonValue());
        QCOMPARE(Channels_->ChannelCount(), 0);

        // x would end the program. Input after the channel is closed does not
        // reach it: a later key, from a new channel, finds the program alive.
        window->Rpc.SendInput(channel, "x");
        const std::uint32_t again = window->Open("s1");
        QCOMPARE(again, 2U);
        window->Rpc.SendInput(again, "q");
        QVERIFY2(window->WaitDump(again, "answers da1=2 cpr=2"),
                 window->Dump(again).constData());
        QVERIFY(!window->Dump(again).contains("bye"));
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
        QCOMPARE(Channels_->Pool().Count(), 1);
        for (const QString& entry : std::as_const(window->Log)) {
            QVERIFY2(!entry.startsWith("session.closed"), qPrintable(entry));
        }
        // The closed channel gets nothing more.
        const qsizetype outputs = window->Log.count("output 1");
        QTest::qWait(50);
        QCOMPARE(window->Log.count("output 1"), outputs);
    }

    void ClosingAChannelThatIsNotThereIsInvalidParams() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        const rpc::Result unknown =
            window->Call("session.close", QJsonObject{{"channel", 99}});
        QVERIFY(!unknown);
        QCOMPARE(unknown.error().Code, INVALID_PARAMS);
        const rpc::Result bad =
            window->Call("session.close", QJsonObject{{"channel", "1"}});
        QVERIFY(!bad);
        QCOMPARE(bad.error().Code, INVALID_PARAMS);

        QVERIFY(
            window->Call("session.close",
                         QJsonObject{{"channel", static_cast<int>(channel)}}));
        const rpc::Result twice =
            window->Call("session.close",
                         QJsonObject{{"channel", static_cast<int>(channel)}});
        QVERIFY(!twice);
        QCOMPARE(twice.error().Code, INVALID_PARAMS);
    }

    void AnExitIsToldToTheChannel() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));
        window->Rpc.SendInput(channel, "e");
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(
            window->Closed.at(0),
            (QJsonObject{{"channel", 1}, {"reason", "exited with code 7"}}));
        QCOMPARE(Channels_->ChannelCount(), 0);
        QCOMPARE(Channels_->Pool().Count(), 0);

        const rpc::Result resized = window->Call(
            "session.resize",
            QJsonObject{{"channel", 1}, {"columns", 90}, {"rows", 20}});
        QVERIFY(!resized);
        QCOMPARE(resized.error().Code, INVALID_PARAMS);
        // Only the exit is told, and once.
        QTest::qWait(50);
        QCOMPARE(window->Closed.size(), 1);
    }

    void AnEvictionIsToldToTheChannel() {
        QVERIFY(Start({.Capacity = 1, .Pty = {}}));
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t first = window->Open("s1");
        QVERIFY(first);
        QVERIFY(window->Open("s2"));
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0),
                 (QJsonObject{{"channel", 1}, {"reason", "evicted"}}));
        QCOMPARE(Channels_->ChannelCount(), 1);
        QCOMPARE(Channels_->Pool().Find(Key("s1")), nullptr);
        QVERIFY(Channels_->Pool().Find(Key("s2")));
    }

    void ARemovedWarmSessionIsClosedWithReasonRemoved() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        QVERIFY(window->Open("s1"));
        QVERIFY(window->Open("s2"));
        Window* second = Connect();
        QVERIFY(second);
        QVERIFY(second->Open("s1"));
        QCOMPARE(Channels_->ChannelCount(), 3);

        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", "fake"}, {"id", "s1"}}));

        // Every channel of the session is told, with the reason "removed".
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(second->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0),
                 (QJsonObject{{"channel", 1}, {"reason", "removed"}}));
        QCOMPARE(second->Closed.at(0),
                 (QJsonObject{{"channel", 1}, {"reason", "removed"}}));
        QCOMPARE(Channels_->ChannelCount(), 1);
        QCOMPARE(Channels_->Pool().Count(), 1);
        QCOMPARE(Channels_->Pool().Find(Key("s1")), nullptr);
        QVERIFY(!Channels_->Pool().Find(Key("s2"))->IsClosed());
    }

    void ARemovalOfAnotherAgentsSessionWithTheSameIdKeepsIt() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t fake = window->Open("s1");
        QVERIFY(fake);
        const rpc::Result other = window->OpenWith(
            QJsonObject{{"agent", "other"}, {"session", "s1"}});
        QVERIFY2(other, qPrintable(Why(other)));
        const int otherChannel = other->toObject().value("channel").toInt();
        QVERIFY(otherChannel > 0);
        QCOMPARE(Channels_->Pool().Count(), 2);

        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", "other"}, {"id", "s1"}}));

        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0), (QJsonObject{{"channel", otherChannel},
                                                    {"reason", "removed"}}));
        QTest::qWait(NOTHING_HAPPENS_MS);
        QCOMPARE(window->Closed.size(), 1);
        QCOMPARE(Channels_->Pool().Count(), 1);
        QCOMPARE(Channels_->ChannelCount(), 1);
        QVERIFY(Channels_->Pool().Find(Key("s1")));
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
        QVERIFY(window->WaitDump(fake, "answers da1=1 cpr=1"));
    }

    void ARemovalOfANonWarmSessionChangesNothing() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        QVERIFY(window->Open("s1"));
        QCOMPARE(Channels_->Pool().Count(), 1);

        // A session that is not warm, an agent that is not served, and
        // payloads that are not a removal at all.
        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", "fake"}, {"id", "s3"}}));
        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", "nobody"}, {"id", "s1"}}));
        QVERIFY(Server_->Bus().Publish("session.removed", QJsonObject{}));
        QVERIFY(Server_->Bus().Publish("session.removed", QJsonValue()));
        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", 1}, {"id", "s1"}}));

        QTest::qWait(NOTHING_HAPPENS_MS);
        QCOMPARE(Channels_->Pool().Count(), 1);
        QCOMPARE(Channels_->ChannelCount(), 1);
        QVERIFY(window->Closed.isEmpty());
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
    }

    void ARemovalAfterTheChannelsAreGoneIsIgnored() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        QVERIFY(window->Open("s1"));
        const std::size_t subscriptions = Server_->Bus().SubscriptionCount();

        // The Server and its bus outlive the channels: the subscription to
        // session.removed must not.
        Channels_.reset();
        QCOMPARE(Server_->Bus().SubscriptionCount(), subscriptions - 1);

        QVERIFY(Server_->Bus().Publish(
            "session.removed", QJsonObject{{"agent", "fake"}, {"id", "s1"}}));
        QTest::qWait(NOTHING_HAPPENS_MS);
        QVERIFY(window->Closed.isEmpty());
    }

    void AClosedConnectionTakesItsChannelsAndLeavesTheSessionWarm() {
        QVERIFY(Start());
        Window* gone = Connect();
        Window* stays = Connect();
        QVERIFY(gone && stays);
        const std::uint32_t channel = gone->Open("s1");
        QVERIFY(channel);
        QVERIFY(gone->Open("s2"));
        const std::uint32_t kept = stays->Open("s1");
        QVERIFY(kept);
        QCOMPARE(Channels_->ChannelCount(), 3);

        gone->Rpc.Disconnect();
        QTRY_COMPARE_WITH_TIMEOUT(Channels_->ChannelCount(), 1, TIMEOUT_MS);
        QCOMPARE(Channels_->Pool().Count(), 2);
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
        QVERIFY(!Channels_->Pool().Find(Key("s2"))->IsClosed());

        // The other connection's channel still works.
        QVERIFY(stays->WaitDump(kept, "answers da1=1 cpr=1"));
        stays->Rpc.SendInput(kept, "q");
        QVERIFY(stays->WaitDump(kept, "answers da1=2 cpr=2"));
    }

    bool OutputPaused(const QString& session) {
        const WarmSession* warm = Channels_->Pool().Find(Key(session));
        return warm != nullptr && warm->IsOutputPaused();
    }

    // A window with a channel on each of the sessions, which then stops
    // reading; returns once roostd has stopped reading all the sessions.
    Window* StalledWindow(const QStringList& sessions) {
        Window* window = Connect();
        if (window == nullptr) {
            return nullptr;
        }
        for (const QString& session : sessions) {
            if (!window->Open(session)) {
                return nullptr;
            }
        }
        window->StopReading();
        for (const QString& session : sessions) {
            // The flood is read in this loop: it takes the events as they come,
            // where qWaitFor sleeps between rounds and starves the PTY.
            const QDeadlineTimer deadline(TIMEOUT_MS);
            while (!OutputPaused(session)) {
                if (deadline.hasExpired()) {
                    return nullptr;
                }
                QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,
                                                50);
            }
        }
        return window;
    }

    void AClosedChannelOfAWindowThatDoesNotReadResumesTheSession() {
        QVERIFY(Start());
        Window* window = StalledWindow({"flood"});
        QVERIFY(window);
        // The answer cannot be read: the window waits for nothing.
        window->Rpc.Request("session.close", QJsonObject{{"channel", 1}});
        QTRY_VERIFY_WITH_TIMEOUT(!OutputPaused("flood"), TIMEOUT_MS);
    }

    void AConnectionThatClosesResumesAllItsSessions() {
        QVERIFY(Start());
        Window* window = StalledWindow({"flood", "flood2"});
        QVERIFY(window);
        window->Rpc.Disconnect();
        QTRY_VERIFY_WITH_TIMEOUT(!OutputPaused("flood"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!OutputPaused("flood2"), TIMEOUT_MS);
    }

    void ASessionWaitsForTheCongestedOneOfTwoConnections() {
        QVERIFY(Start());
        Window* slow = StalledWindow({"flood"});
        QVERIFY(slow);
        Window* other = Connect();
        QVERIFY(other);
        const std::uint32_t channel = other->Open("flood");
        QVERIFY(channel);
        // The channel of a window that reads does not lift the pause.
        QVERIFY(OutputPaused("flood"));
        slow->ResumeReading();
        QTRY_VERIFY_WITH_TIMEOUT(!OutputPaused("flood"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            other->Log.contains(QString("output %1").arg(channel)), TIMEOUT_MS);
    }

    void AWindowThatDoesNotReadAtAllIsClosedAndTheSessionGoesOn() {
        QVERIFY(Start());
        Server_->SetStallTimeout(100ms);
        Window* slow = Connect();
        QVERIFY(slow);
        QVERIFY(slow->Open("flood"));
        slow->StopReading();
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("does not read its messages"));
        const QDeadlineTimer deadline(TIMEOUT_MS);
        while (Server_->ConnectionCount() > 0) {
            QVERIFY(!deadline.hasExpired());
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        }

        Window* other = Connect();
        QVERIFY(other);
        const std::uint32_t channel = other->Open("flood");
        QVERIFY(channel);
        QTRY_VERIFY_WITH_TIMEOUT(
            other->Log.contains(QString("output %1").arg(channel)), TIMEOUT_MS);
    }

    void AChannelOfAnotherConnectionIsNotThere() {
        QVERIFY(Start());
        Window* owner = Connect();
        Window* stranger = Connect();
        QVERIFY(owner && stranger);
        const std::uint32_t channel = owner->Open("s1");
        QCOMPARE(channel, 1U);
        QVERIFY(owner->WaitDump(channel, "answers da1=1 cpr=1"));

        const QJsonObject resize{{"channel", 1}, {"columns", 90}, {"rows", 20}};
        const rpc::Result resized = stranger->Call("session.resize", resize);
        QVERIFY(!resized);
        QCOMPARE(resized.error().Code, INVALID_PARAMS);
        const rpc::Result closed =
            stranger->Call("session.close", QJsonObject{{"channel", 1}});
        QVERIFY(!closed);
        QCOMPARE(closed.error().Code, INVALID_PARAMS);
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(), PtySize{});
        QCOMPARE(Channels_->ChannelCount(), 1);

        // x from the stranger would end the program; q after it, from the
        // owner, finds it alive. The input of the stranger is read first.
        stranger->Rpc.SendInput(1, "x");
        owner->Rpc.SendInput(channel, "q");
        QVERIFY2(owner->WaitDump(channel, "answers da1=2 cpr=2"),
                 owner->Dump(channel).constData());
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());

        // A number of its own in the stranger's table is its own channel.
        QCOMPARE(stranger->Open("s2"), 1U);
        QVERIFY(stranger->WaitDump(1, "answers da1=1 cpr=1"));
        stranger->Rpc.SendInput(1, "q");
        QVERIFY(stranger->WaitDump(1, "answers da1=2 cpr=2"));
        // The owner's program did not get the stranger's q: it would ask
        // again and count a third answer. q draws no input row, so the
        // answers are what tells; a leaked q may arrive late, hence the
        // window.
        QTest::qWait(NOTHING_HAPPENS_MS);
        const QByteArray ownerScreen = owner->Dump(1);
        QVERIFY2(ownerScreen.contains("answers da1=2 cpr=2"),
                 ownerScreen.constData());
    }

    void InputForAnUnknownChannelIsDropped() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));
        window->Rpc.SendInput(0, "x");
        window->Rpc.SendInput(7, "x");
        window->Rpc.SendInput(channel, "q");
        QVERIFY(window->WaitDump(channel, "answers da1=2 cpr=2"));
        QVERIFY(window->Rpc.IsConnected());
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
    }

    void OpeningFails_data() {
        QTest::addColumn<QString>("agent");
        QTest::addColumn<QString>("session");
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("message");
        QTest::newRow("unknown agent") << "nobody" << "s1" << INVALID_PARAMS
                                       << "no plugin serves agent nobody";
        QTest::newRow("cannot be attached to")
            << "fake" << "null" << INVALID_PARAMS
            << "session null of agent fake cannot be attached to";
        QTest::newRow("the adapter's error")
            << "fake" << "broken" << 5 << "no way";
        QTest::newRow("the program does not start")
            << "fake" << "missing" << INTERNAL_ERROR << "";
    }

    void OpeningFails() {
        QFETCH(QString, agent);
        QFETCH(QString, session);
        QFETCH(int, code);
        QFETCH(QString, message);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const rpc::Result opened = window->OpenWith(
            QJsonObject{{"agent", agent}, {"session", session}});
        QVERIFY(!opened);
        QCOMPARE(opened.error().Code, code);
        if (message.isEmpty()) {
            QVERIFY(!opened.error().Message.isEmpty());
        } else {
            QCOMPARE(opened.error().Message, message);
        }
        QCOMPARE(window->Log, QStringList{QString("error %1").arg(code)});
        QCOMPARE(Channels_->ChannelCount(), 0);
        QCOMPARE(Channels_->Pool().Count(), 0);
        // The connection is fine, and the next open gets channel 1.
        QCOMPARE(window->Open("s1"), 1U);
    }

    void BadOpenParametersAreInvalidParams_data() {
        QTest::addColumn<QJsonValue>("params");
        const auto with = [](const QString& key, const QJsonValue& value) {
            QJsonObject params{{"agent", "fake"}, {"session", "s1"}};
            params.insert(key, value);
            return QJsonValue(params);
        };
        QTest::newRow("no params") << QJsonValue(QJsonValue::Undefined);
        QTest::newRow("array") << QJsonValue(QJsonArray{"fake", "s1"});
        QTest::newRow("no agent") << QJsonValue(QJsonObject{{"session", "s1"}});
        QTest::newRow("no session")
            << QJsonValue(QJsonObject{{"agent", "fake"}});
        QTest::newRow("agent as number") << with("agent", 1);
        QTest::newRow("session as number") << with("session", 1);
        QTest::newRow("zero columns") << with("columns", 0);
        QTest::newRow("zero rows") << with("rows", 0);
        QTest::newRow("too many columns") << with("columns", 2001);
        QTest::newRow("too many rows") << with("rows", 2001);
        QTest::newRow("negative rows") << with("rows", -1);
        QTest::newRow("fractional columns") << with("columns", 80.5);
        QTest::newRow("columns as string") << with("columns", "80");
        QTest::newRow("null rows") << with("rows", QJsonValue());
        QTest::newRow("only columns") << with("columns", 100);
        QTest::newRow("only rows") << with("rows", 30);
    }

    void BadOpenParametersAreInvalidParams() {
        QFETCH(QJsonValue, params);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const rpc::Result opened = window->OpenWith(params);
        QVERIFY(!opened);
        QCOMPARE(opened.error().Code, INVALID_PARAMS);
        QCOMPARE(Channels_->ChannelCount(), 0);
        QCOMPARE(Channels_->Pool().Count(), 0);
    }

    void TheLargestSizeIsOpened() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel =
            window->Open("s1", {{"columns", 2000}, {"rows", 1}});
        QVERIFY2(channel, qPrintable(Why(window->LastOpen)));
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(),
                 (PtySize{.Columns = 2000, .Rows = 1}));
    }

    void AClosedChannelGetsNoMoreOutput() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t closed = window->Open("s1");
        QVERIFY(closed);
        QVERIFY(window->WaitDump(closed, "answers da1=1 cpr=1"));
        const rpc::Result result =
            window->Call("session.close",
                         QJsonObject{{"channel", static_cast<int>(closed)}});
        QVERIFY2(result, qPrintable(Why(result)));
        const qsizetype outputs =
            window->Log.count(QString("output %1").arg(closed));

        // The session prints again, as the answer to a key on another channel.
        const std::uint32_t other = window->Open("s1");
        QVERIFY2(other, qPrintable(Why(window->LastOpen)));
        QVERIFY(other != closed);
        window->Rpc.SendInput(other, "q");
        QVERIFY2(window->WaitDump(other, "answers da1=2 cpr=2"),
                 window->Dump(other).constData());
        QTest::qWait(50);
        QCOMPARE(window->Log.count(QString("output %1").arg(closed)), outputs);
    }

    void AConnectionClosedDuringTheAttachOpensNothing() {
        QVERIFY(Start());
        Window* gone = Connect();
        Window* stays = Connect();
        QVERIFY(gone && stays);
        // The backend is up and answers: this one is turned down.
        QVERIFY(!stays->OpenWith(
            QJsonObject{{"agent", "fake"}, {"session", "null"}}));

        // The client leaves before the adapter answers: the adapter sits on
        // the answer, and the server sees the connection closed meanwhile.
        QSignalSpy closed(Server_.get(), &Server::ConnectionClosed);
        const QFuture<rpc::Result> pending = gone->Rpc.Request(
            "session.open",
            QJsonObject{{"agent", "fake"}, {"session", "slow"}});
        Q_UNUSED(pending);
        // The server answers in the order it reads: once it has answered this,
        // it has taken the open and asked the adapter.
        QVERIFY(!gone->Call("session.close", QJsonObject{{"channel", 99}}));
        gone->Rpc.Disconnect();
        QVERIFY(closed.wait(TIMEOUT_MS));

        // The adapter answers one request at a time, in order: this turn-down
        // comes after the answer to the open of the gone window, and the
        // server completes the answers in the order they come.
        QVERIFY(!stays->OpenWith(
            QJsonObject{{"agent", "fake"}, {"session", "null"}}));
        QCOMPARE(Channels_->ChannelCount(), 0);
        QCOMPARE(Channels_->Pool().Count(), 0);
    }

    void InputAndOpeningCountAsViewing_data() {
        QTest::addColumn<bool>("byInput");
        QTest::newRow("input") << true;
        QTest::newRow("opening again") << false;
    }

    void InputAndOpeningCountAsViewing() {
        QFETCH(bool, byInput);
        QVERIFY(Start({.Capacity = 2, .Pty = {}}));
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t first = window->Open("s1");
        const std::uint32_t second = window->Open("s2");
        QVERIFY(first && second);
        QVERIFY(window->WaitDump(first, "answers da1=1 cpr=1"));
        if (byInput) {
            window->Rpc.SendInput(first, "z");
            QVERIFY2(window->WaitDump(first, "input z total=1"),
                     window->Dump(first).constData());
        } else {
            QVERIFY(window->Open("s1"));
        }

        // s2 was viewed the longest ago.
        QVERIFY(window->Open("s3"));
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0),
                 (QJsonObject{{"channel", static_cast<int>(second)},
                              {"reason", "evicted"}}));
        QVERIFY(Channels_->Pool().Find(Key("s1")));
        QCOMPARE(Channels_->Pool().Find(Key("s2")), nullptr);
        QVERIFY(Channels_->Pool().Find(Key("s3")));
    }

    void AViewKeepsASessionFromEviction() {
        QVERIFY(Start({.Capacity = 2, .Pty = {}}));
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t first = window->Open("s1");
        const std::uint32_t second = window->Open("s2");
        QVERIFY(first && second);

        const rpc::Result viewed = window->Call(
            "session.view", QJsonObject{{"channel", static_cast<int>(first)}});
        QVERIFY(viewed);
        QVERIFY(viewed->isNull());

        // s2 was viewed the longest ago.
        QVERIFY(window->Open("s3"));
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0),
                 (QJsonObject{{"channel", static_cast<int>(second)},
                              {"reason", "evicted"}}));
        QVERIFY(Channels_->Pool().Find(Key("s1")));
        QCOMPARE(Channels_->Pool().Find(Key("s2")), nullptr);
        QVERIFY(Channels_->Pool().Find(Key("s3")));
    }

    void AViewOfAnUnknownChannelIsInvalidParams() {
        QVERIFY(Start());
        Window* owner = Connect();
        Window* stranger = Connect();
        QVERIFY(owner && stranger);
        QCOMPARE(owner->Open("s1"), 1U);

        const auto expectInvalid = [](Window* window,
                                      const QJsonValue& params) {
            const rpc::Result result = window->Call("session.view", params);
            QVERIFY(!result);
            QCOMPARE(result.error().Code, INVALID_PARAMS);
        };
        expectInvalid(owner, QJsonObject{{"channel", 99}});
        expectInvalid(stranger, QJsonObject{{"channel", 1}});
        expectInvalid(owner, QJsonObject{});
        expectInvalid(owner, QJsonObject{{"channel", "1"}});
        QCOMPARE(Channels_->ChannelCount(), 1);
    }

    void AViewChangesNothingButTheViewingOrder() {
        QVERIFY(Start());
        Window* viewer = Connect();
        Window* other = Connect();
        QVERIFY(viewer && other);
        const std::uint32_t channel = viewer->Open("s1");
        const std::uint32_t shared = other->Open("s1");
        QVERIFY(channel && shared);
        // The program has said all it has to say.
        QVERIFY(viewer->WaitDump(channel, "answers da1=1 cpr=1"));
        QVERIFY(other->WaitDump(shared, "answers da1=1 cpr=1"));
        const qsizetype viewerLog = viewer->Log.size();
        const qsizetype otherLog = other->Log.size();
        const PtySize size = Channels_->Pool().Find(Key("s1"))->Size();

        const rpc::Result viewed =
            viewer->Call("session.view",
                         QJsonObject{{"channel", static_cast<int>(channel)}});
        QVERIFY(viewed);
        QVERIFY(viewed->isNull());

        // No notification, frame or other change on either connection.
        QTest::qWait(NOTHING_HAPPENS_MS);
        QCOMPARE(viewer->Log.size(), viewerLog);
        QCOMPARE(other->Log.size(), otherLog);
        QVERIFY(viewer->Closed.isEmpty());
        QVERIFY(other->Closed.isEmpty());
        QCOMPARE(Channels_->Pool().Find(Key("s1"))->Size(), size);
        QCOMPARE(Channels_->ChannelCount(), 2);
        QVERIFY(!Channels_->Pool().Find(Key("s1"))->IsClosed());
    }

    void AViewOfAClosedChannelIsInvalidParams() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        const QJsonObject params{{"channel", static_cast<int>(channel)}};
        QVERIFY(window->Call("session.view", params));
        QVERIFY(window->Call("session.close", params));

        const rpc::Result viewed = window->Call("session.view", params);
        QVERIFY(!viewed);
        QCOMPARE(viewed.error().Code, INVALID_PARAMS);
        QCOMPARE(Channels_->ChannelCount(), 0);
        QVERIFY(Channels_->Pool().Find(Key("s1")));
    }

    // The list a restarted window prefetches from: most recently viewed
    // first, and a view reorders it.
    void WarmSessionsAreListedMostRecentFirst() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t first = window->Open("s1");
        QVERIFY(first);
        QVERIFY(window->Open("s2"));
        QCOMPARE(WarmList(*window), (QStringList{"fake/s2", "fake/s1"}));

        QVERIFY(window->Call(
            "session.view", QJsonObject{{"channel", static_cast<int>(first)}}));

        QCOMPARE(WarmList(*window), (QStringList{"fake/s1", "fake/s2"}));
        // Asking does not change what it answers.
        QCOMPARE(WarmList(*window), (QStringList{"fake/s1", "fake/s2"}));
    }

    void AnEmptyPoolListsNoWarmSessions() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);

        const rpc::Result warm = window->Call("sessions.warm");

        QVERIFY2(warm, qPrintable(Why(warm)));
        QCOMPARE(*warm, QJsonValue(QJsonObject{{"sessions", QJsonArray()}}));
    }

    void OutputDuringAnOpenIsNeitherLostNorRepeated() {
        QVERIFY(Start());
        Window* first = Connect();
        Window* second = Connect();
        QVERIFY(first && second);
        const std::uint32_t one = first->Open("stream");
        QVERIFY2(one, qPrintable(Why(first->LastOpen)));
        // The program is printing: the second window comes in the middle.
        QVERIFY(QTest::qWaitFor(
            [&] { return first->Log.count("output 1") > 0; }, TIMEOUT_MS));
        const std::uint32_t other = second->Open("stream");
        QVERIFY2(other, qPrintable(Why(second->LastOpen)));
        QVERIFY(first->WaitDump(one, "done"));
        QVERIFY(second->WaitDump(other, "done"));

        const QByteArray daemon = DaemonDump(*Channels_, "stream");
        QCOMPARE(first->Dump(one), daemon);
        QCOMPARE(second->Dump(other), daemon);
    }

    // shell.spawn with a command; the id, or the error.
    static QString SpawnShell(Window& window, const QStringList& command) {
        const rpc::Result spawned = window.Call(
            "shell.spawn",
            QJsonObject{{"command", QJsonArray::fromStringList(command)}});
        return spawned ? spawned->toObject().value("id").toString()
                       : Why(spawned);
    }

    static std::uint32_t OpenShell(Window& window, const QString& id) {
        const rpc::Result opened =
            window.OpenWith(QJsonObject{{"agent", "shell"}, {"session", id}});
        return opened ? static_cast<std::uint32_t>(
                            opened->toObject().value("channel").toInt())
                      : 0;
    }

    static QStringList ShellIds(Window& window) {
        QStringList ids;
        const rpc::Result list = window.Call("shells.list");
        if (list) {
            for (const QJsonValue shell :
                 list->toObject().value("shells").toArray()) {
                ids << shell.toObject().value("id").toString();
            }
        }
        return ids;
    }

    void ShellIdsDifferBetweenRoostdRuns() {
        QVERIFY(Start());
        Window* first = Connect();
        QVERIFY(first);
        const QString before = SpawnShell(*first, {"/bin/cat"});
        QVERIFY2(before.startsWith("shell-"), qPrintable(before));
        cleanup();
        init();
        QVERIFY(Start());
        Window* second = Connect();
        QVERIFY(second);
        const QString after = SpawnShell(*second, {"/bin/cat"});
        QVERIFY2(after.startsWith("shell-"), qPrintable(after));
        QVERIFY2(after != before, qPrintable(after));
    }

    void AShellSurvivesFiveAgentSessionsAndEchoesInput() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString id = SpawnShell(*window, {"/bin/cat"});
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        const std::uint32_t shell = OpenShell(*window, id);
        QVERIFY(shell);
        window->Rpc.SendInput(shell, "hello\n");
        QVERIFY2(window->WaitDump(shell, "hello"),
                 window->Dump(shell).constData());

        // Five sessions through a pool of four: each eviction is the pool's.
        QVERIFY(window->Open("s1"));
        QVERIFY(window->Open("s2"));
        QVERIFY(window->Open("s3"));
        QVERIFY(window->Open("stream"));
        QVERIFY(window->Open("slow"));
        QCOMPARE(Channels_->Pool().Count(), 4);
        QTRY_VERIFY_WITH_TIMEOUT(window->Closed.size() >= 1, TIMEOUT_MS);
        for (const QJsonObject& closed : window->Closed) {
            QCOMPARE(closed.value("reason").toString(), QString("evicted"));
        }

        QCOMPARE(ShellIds(*window), QStringList{id});
        window->Rpc.SendInput(shell, "again\n");
        QVERIFY2(window->WaitDump(shell, "again"),
                 window->Dump(shell).constData());
        // Not an agent session: not warm.
        for (const QString& key : WarmList(*window)) {
            QVERIFY(!key.startsWith("shell/"));
        }
    }

    void AKilledShellLeavesTheListAndItsChannelsAreClosed() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString id = SpawnShell(*window, {"/bin/cat"});
        const std::uint32_t shell = OpenShell(*window, id);
        QVERIFY2(shell, qPrintable(id));

        QVERIFY(window->Call("shell.kill", QJsonObject{{"id", id}}));

        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0).value("channel").toInt(),
                 static_cast<int>(shell));
        QCOMPARE(window->Closed.at(0).value("reason").toString(),
                 QString("killed"));
        QCOMPARE(ShellIds(*window), QStringList());
        const rpc::Result again =
            window->Call("shell.kill", QJsonObject{{"id", id}});
        QVERIFY(!again);
        QCOMPARE(again.error().Code, INVALID_PARAMS);
        QCOMPARE(OpenShell(*window, id), 0U);
    }

    void AShellThatExitsClosesItsChannelsWithTheExitCode() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString id =
            SpawnShell(*window, {"/bin/sh", "-c", "read x; exit 3"});
        const std::uint32_t shell = OpenShell(*window, id);
        QVERIFY2(shell, qPrintable(id));

        window->Rpc.SendInput(shell, "go\n");

        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0).value("reason").toString(),
                 QString("exited with code 3"));
        QTRY_COMPARE_WITH_TIMEOUT(ShellIds(*window), QStringList(), TIMEOUT_MS);
    }

    void AShellDiesWithItsWindowAndOthersCannotTouchIt() {
        QVERIFY(Start());
        Window* window = Connect();
        Window* other = Connect();
        QVERIFY(window && other);
        const QString pidFile = Dir_->filePath("shell.pid");
        const QString id = SpawnShell(
            *window,
            {"/bin/sh", "-c", "echo $$ > '" + pidFile + "'; exec sleep 60"});
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        qint64 pid = 0;
        QVERIFY(QTest::qWaitFor(
            [&] {
                QFile file(pidFile);
                return file.open(QIODevice::ReadOnly) &&
                       (pid = file.readAll().trimmed().toLongLong()) > 0;
            },
            TIMEOUT_MS));

        // Another window neither lists, opens nor kills it.
        QCOMPARE(ShellIds(*other), QStringList());
        QCOMPARE(OpenShell(*other, id), 0U);
        const rpc::Result killed =
            other->Call("shell.kill", QJsonObject{{"id", id}});
        QVERIFY(!killed);
        QCOMPARE(killed.error().Code, INVALID_PARAMS);
        QCOMPARE(::kill(static_cast<pid_t>(pid), 0), 0);

        Windows_.erase(Windows_.begin());

        QTRY_VERIFY_WITH_TIMEOUT(::kill(static_cast<pid_t>(pid), 0) != 0,
                                 TIMEOUT_MS);
    }

    // A fake login shell that records its arguments, directory and
    // environment, then leaves.
    QString WriteFakeShell() {
        const QString path = Dir_->filePath("fake-shell");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            return {};
        }
        file.write(
            "#!/bin/sh\n"
            "{ echo \"args=$*\"; echo \"pwd=$(pwd -P)\"; env; echo done; } "
            "> '" +
            Dir_->filePath("shell.out").toUtf8() + "'\n");
        file.close();
        file.setPermissions(file.permissions() | QFileDevice::ExeOwner);
        return path;
    }

    // The lines of what the fake shell wrote, once it is done.
    QStringList FakeShellOutput() {
        QStringList lines;
        const bool done = QTest::qWaitFor(
            [&] {
                QFile file(Dir_->filePath("shell.out"));
                lines.clear();
                if (file.open(QIODevice::ReadOnly)) {
                    lines = QString::fromUtf8(file.readAll()).split('\n');
                }
                return lines.contains("done");
            },
            TIMEOUT_MS);
        return done ? lines : QStringList();
    }

    void ADefaultShellIsALoginShellInTheTerminalEnvironment() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString shell = WriteFakeShell();
        QVERIFY(!shell.isEmpty());
        const QString home = Dir_->filePath("home");
        QVERIFY(QDir().mkpath(home));
        // Restored at the end: the environment is the process's.
        const std::vector<const char*> names{"SHELL",
                                             "HOME",
                                             "TERM",
                                             "TMUX",
                                             "TERM_PROGRAM",
                                             "TERM_SESSION_ID",
                                             "ITERM_PROFILE",
                                             "GHOSTTY_RESOURCES_DIR",
                                             "KITTY_WINDOW_ID",
                                             "LC_TERMINAL",
                                             "WEZTERM_PANE"};
        std::vector<std::optional<QByteArray>> saved;
        for (const char* name : names) {
            saved.push_back(qEnvironmentVariableIsSet(name)
                                ? std::optional(qgetenv(name))
                                : std::nullopt);
        }
        qputenv("SHELL", shell.toUtf8());
        qputenv("HOME", home.toUtf8());
        qputenv("TERM", "dumb");
        qputenv("TERM_PROGRAM", "iTerm.app");
        qputenv("TERM_SESSION_ID", "w0t0p0");
        qputenv("ITERM_PROFILE", "x");
        qputenv("GHOSTTY_RESOURCES_DIR", "/x");
        qputenv("KITTY_WINDOW_ID", "1");
        qputenv("TMUX", "/tmp/tmux,1,0");
        qputenv("LC_TERMINAL", "iTerm2");
        qputenv("WEZTERM_PANE", "3");
        const auto restore = qScopeGuard([&] {
            for (size_t i = 0; i < names.size(); ++i) {
                if (saved[i]) {
                    qputenv(names[i], *saved[i]);
                } else {
                    qunsetenv(names[i]);
                }
            }
        });
        // The directory is not there: the shell starts in $HOME.
        const rpc::Result spawned = window->Call(
            "shell.spawn", QJsonObject{{"cwd", Dir_->filePath("missing")}});
        QVERIFY2(spawned, qPrintable(Why(spawned)));
        const QStringList lines = FakeShellOutput();
        QVERIFY(!lines.isEmpty());
        QVERIFY2(lines.contains("args=-l"), qPrintable(lines.join('\n')));
        QVERIFY2(lines.contains("pwd=" + QFileInfo(home).canonicalFilePath()),
                 qPrintable(lines.join('\n')));
        for (const QString& line :
             {QString("TERM=xterm-256color"), QString("COLORTERM=truecolor"),
              QString("TERM_PROGRAM=roost"),
              "TERM_PROGRAM_VERSION=" +
                  QString::fromStdString(roost::RoostVersion())}) {
            QVERIFY2(lines.contains(line), qPrintable(line));
        }
        for (const QString& line : lines) {
            for (const char* name :
                 {"TERM_SESSION_ID=", "ITERM_", "GHOSTTY_", "KITTY_",
                  "TMUX=", "LC_TERMINAL", "WEZTERM_"}) {
                QVERIFY2(!line.startsWith(name), qPrintable(line));
            }
        }
    }

    // $SHELL comes from whatever started roostd; the passwd shell is the
    // user's own. The fake shell writes shell.out, /bin/sh does not.
    void ThePasswdShellWinsOverShell() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        PasswdShell_ = WriteFakeShell();
        QVERIFY(!PasswdShell_.isEmpty());
        const std::optional<QByteArray> saved =
            qEnvironmentVariableIsSet("SHELL") ? std::optional(qgetenv("SHELL"))
                                               : std::nullopt;
        const auto restore = qScopeGuard(
            [&] { saved ? qputenv("SHELL", *saved) : qunsetenv("SHELL"); });
        qputenv("SHELL", "/bin/sh");
        const rpc::Result spawned = window->Call("shell.spawn");
        QVERIFY2(spawned, qPrintable(Why(spawned)));
        const QStringList lines = FakeShellOutput();
        QVERIFY(!lines.isEmpty());
        QVERIFY2(lines.contains("args=-l"), qPrintable(lines.join('\n')));
    }

    void AnUnusablePasswdShellFallsThroughToShell_data() {
        QTest::addColumn<QString>("passwd");
        QTest::newRow("empty") << QString();
        QTest::newRow("relative") << QString("fake-shell");
        QTest::newRow("missing") << QString("/nonexistent/shell");
        QTest::newRow("directory") << QString("/tmp");
        QTest::newRow("not executable") << QString("@plain");
        QTest::newRow("nologin") << QString("@sbin/nologin");
        QTest::newRow("false") << QString("@bin/false");
    }

    void AnUnusablePasswdShellFallsThroughToShell() {
        QFETCH(QString, passwd);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString shell = WriteFakeShell();
        QVERIFY(!shell.isEmpty());
        if (passwd.startsWith('@')) {
            // An executable named like the system's own (the host's are not
            // used), except "plain", which is not executable.
            passwd = Dir_->filePath(passwd.mid(1));
            QVERIFY(QDir().mkpath(QFileInfo(passwd).path()));
            QFile file(passwd);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("#!/bin/sh\n");
            file.close();
            if (QFileInfo(passwd).fileName() != "plain") {
                file.setPermissions(file.permissions() | QFileDevice::ExeOwner);
            }
        }
        PasswdShell_ = passwd;
        const std::optional<QByteArray> saved =
            qEnvironmentVariableIsSet("SHELL") ? std::optional(qgetenv("SHELL"))
                                               : std::nullopt;
        const auto restore = qScopeGuard(
            [&] { saved ? qputenv("SHELL", *saved) : qunsetenv("SHELL"); });
        qputenv("SHELL", shell.toUtf8());
        const rpc::Result spawned = window->Call("shell.spawn");
        QVERIFY2(spawned, qPrintable(Why(spawned)));
        const QStringList lines = FakeShellOutput();
        QVERIFY(!lines.isEmpty());
        QVERIFY2(lines.contains("args=-l"), qPrintable(lines.join('\n')));
    }

    void WithNothingUsableTheShellIsBinSh_data() {
        QTest::addColumn<bool>("shellSet");
        QTest::addColumn<QString>("shell");
        QTest::newRow("no SHELL") << false << QString();
        QTest::newRow("empty SHELL") << true << QString();
        QTest::newRow("relative SHELL") << true << QString("zsh");
        QTest::newRow("missing SHELL") << true << QString("/nonexistent/sh");
    }

    void WithNothingUsableTheShellIsBinSh() {
        QFETCH(bool, shellSet);
        QFETCH(QString, shell);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        PasswdShell_ = "/nonexistent/passwd-shell";
        const std::optional<QByteArray> saved =
            qEnvironmentVariableIsSet("SHELL") ? std::optional(qgetenv("SHELL"))
                                               : std::nullopt;
        const auto restore = qScopeGuard(
            [&] { saved ? qputenv("SHELL", *saved) : qunsetenv("SHELL"); });
        if (shellSet) {
            qputenv("SHELL", shell.toUtf8());
        } else {
            qunsetenv("SHELL");
        }
        const rpc::Result spawned = window->Call("shell.spawn");
        QVERIFY2(spawned, qPrintable(Why(spawned)));
        const std::uint32_t channel =
            OpenShell(*window, spawned->toObject().value("id").toString());
        QVERIFY(channel);
        window->Rpc.SendInput(channel, "echo sh=$0\n");
        QVERIFY2(window->WaitDump(channel, "sh=/bin/sh"),
                 window->Dump(channel).constData());
    }

    void AnExistingDirectoryIsTheShellsDirectory() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString dir = Dir_->filePath("work");
        QVERIFY(QDir().mkpath(dir));
        const QString id = [&] {
            const rpc::Result spawned = window->Call(
                "shell.spawn",
                QJsonObject{{"command", QJsonArray{WriteFakeShell()}},
                            {"cwd", dir}});
            return spawned ? spawned->toObject().value("id").toString()
                           : Why(spawned);
        }();
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        const QStringList lines = FakeShellOutput();
        QVERIFY2(lines.contains("pwd=" + QFileInfo(dir).canonicalFilePath()),
                 qPrintable(lines.join('\n')));
        // An explicit command is run as given, without -l.
        QVERIFY2(lines.contains("args="), qPrintable(lines.join('\n')));
    }

    void BadShellParamsAreInvalidParams() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        for (const QJsonObject& params : {
                 QJsonObject{{"command", "sh"}},
                 QJsonObject{{"command", QJsonArray()}},
                 QJsonObject{{"command", QJsonArray{1}}},
                 QJsonObject{{"cwd", 1}},
                 QJsonObject{{"columns", 80}},
             }) {
            const rpc::Result spawned = window->Call("shell.spawn", params);
            QVERIFY(!spawned);
            QCOMPARE(spawned.error().Code, INVALID_PARAMS);
        }
        const rpc::Result missing = window->Call(
            "shell.spawn",
            QJsonObject{{"command", QJsonArray{"/nonexistent/roost-shell"}}});
        QVERIFY(!missing);
        QCOMPARE(missing.error().Code, INTERNAL_ERROR);
        QCOMPARE(ShellIds(*window), QStringList());
    }

    void APasteWaitsForBracketedPasteAndGoesInMarkersBeforeTheKeys() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel);
        QVERIFY(window->WaitDump(channel, "answers da1=1 cpr=1"));

        const QFuture<rpc::Result> sent = window->Rpc.Request(
            "session.send", SendParams("s1", "hello", QJsonArray{"Enter"}));
        // The next request is answered after the send was taken: the send is
        // waiting, and nothing has been typed.
        QVERIFY(window->Call("sessions.warm"));
        QVERIFY(!sent.isFinished());
        QVERIFY(!DaemonShows("s1", "input "));

        // The program is ready; the paste follows, then Enter.
        window->Rpc.SendInput(channel, "p");
        QVERIFY(WaitFor(sent));
        QVERIFY2(sent.result(), qPrintable(Why(sent.result())));
        QVERIFY(sent.result()->isNull());
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "raw \\x1b[200~hello\\x1b[201~\\x0d"),
            TIMEOUT_MS);
    }

    // What the chat sends after pictures with no text: a paste of one space
    // with the Enter.
    void APasteOfOneSpaceWithEnterGoesAsBytes() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        QVERIFY(OpenReadyForPaste(window));
        QVERIFY(window->Call("session.send",
                             SendParams("s1", " ", QJsonArray{"Enter"})));
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "\\x1b[200~ \\x1b[201~\\x0d"), TIMEOUT_MS);
    }

    void AnEscapeInsideAPasteDoesNotEndIt() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window && OpenReadyForPaste(window));
        const rpc::Result sent =
            window->Call("session.send",
                         SendParams("s1", "a\x1b[201~\r", QJsonArray{"Enter"}));
        QVERIFY2(sent, qPrintable(Why(sent)));
        // The ESC is a space, the CR stays; the only ESC[201~ is ours.
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "raw \\x1b[200~a [201~\\x0d\\x1b[201~\\x0d"),
            TIMEOUT_MS);
    }

    void ANewlineInAPasteStaysANewlineInsideTheMarkers() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window && OpenReadyForPaste(window));
        QVERIFY(window->Call("session.send", SendParams("s1", "one\ntwo")));
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "raw \\x1b[200~one\\x0atwo\\x1b[201~"),
            TIMEOUT_MS);
    }

    static QJsonObject EnterWhenShown(const QJsonValue& text) {
        return {{"agent", "fake"},
                {"session", "s1"},
                {"whenShown",
                 QJsonObject{{"text", text}, {"keys", QJsonArray{"Enter"}}}}};
    }

    static QJsonObject With(QJsonObject params, const QString& key,
                            const QJsonValue& value) {
        params.insert(key, value);
        return params;
    }

    // s1 of fake_tui has printed the bytes and reads on: what it gets from now
    // on is line 7, after "reply ".
    bool Print(Window* window, std::uint32_t channel, const QByteArray& bytes) {
        window->Rpc.SendInput(channel, "Q" + bytes);
        return QTest::qWaitFor([&] { return DaemonShows("s1", "reply "); },
                               TIMEOUT_MS);
    }

    void KeysGoWhenTheScreenShowsTheText_data() {
        QTest::addColumn<QByteArray>("printed");
        QTest::addColumn<QString>("whenShown");
        QTest::newRow("as written")
            << QByteArray("\x1b[12;3HSwitch model?") << "Switch model?";
        QTest::newRow("cursor moves for spaces")
            << QByteArray("\x1b[12;1HSwitch\x1b[12;11Hmodel?")
            << " Switch  model? ";
        QTest::newRow("wide characters")
            << QByteArray("\x1b[12;1H\xe6\xa8\xa1\xe5\x9e\x8b ok")
            << QString::fromUtf8("\xe6\xa8\xa1\xe5\x9e\x8b ok");
    }

    void KeysGoWhenTheScreenShowsTheText() {
        QFETCH(QByteArray, printed);
        QFETCH(QString, whenShown);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        QVERIFY(Print(window, channel, printed));
        const rpc::Result sent =
            window->Call("session.send", EnterWhenShown(whenShown));
        QVERIFY2(sent, qPrintable(Why(sent)));
        QTRY_VERIFY_WITH_TIMEOUT(DaemonShows("s1", "reply \\x0d"), TIMEOUT_MS);
    }

    void KeysAreNotWrittenWhenTheScreenDoesNotShowTheText_data() {
        QTest::addColumn<QByteArray>("printed");
        QTest::addColumn<bool>("inHistory");
        QTest::newRow("absent") << QByteArray("\x1b[12;1HAllow this?") << false;
        QTest::newRow("split over two rows")
            << QByteArray("\x1b[12;1HSwitch\x1b[13;1Hmodel?") << false;
        QTest::newRow("was there and is erased")
            << QByteArray("\x1b[12;1HSwitch model?\x1b[12;1H\x1b[2K") << false;
        // Printed on the last row and scrolled off the screen.
        QTest::newRow("history only")
            << QByteArray("\x1b[24;1HSwitch model?") + QByteArray(30, '\n')
            << true;
    }

    void KeysAreNotWrittenWhenTheScreenDoesNotShowTheText() {
        QFETCH(QByteArray, printed);
        QFETCH(bool, inHistory);
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        QVERIFY(Print(window, channel, printed));
        // The dump has the history too.
        QCOMPARE(DaemonShows("s1", "Switch model?"), inHistory);
        const rpc::Result sent =
            window->Call("session.send", EnterWhenShown("Switch model?"));
        QVERIFY(!sent);
        QCOMPARE(sent.error().Code, INTERNAL_ERROR);
        QCOMPARE(sent.error().Data,
                 QJsonValue(QJsonObject{{"notShown", true}}));
        // z comes after anything the send wrote: nothing did.
        window->Rpc.SendInput(channel, "z");
        QVERIFY(QTest::qWaitFor([&] { return DaemonShows("s1", "reply z"); },
                                TIMEOUT_MS));
    }

    void EscapeIsEncodedByTheModesOfTheTerminal() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        // The Kitty flags first: from p on the program takes all as raw.
        window->Rpc.SendInput(channel, "k");
        QVERIFY(window->WaitDump(channel, "kitty 7"));
        QVERIFY(QTest::qWaitFor([&] { return DaemonShows("s1", "kitty 7"); },
                                TIMEOUT_MS));
        window->Rpc.SendInput(channel, "p");
        QVERIFY(QTest::qWaitFor([&] { return DaemonShows("s1", "raw "); },
                                TIMEOUT_MS));
        QVERIFY(window->Call("session.send", SendParams("s1", QJsonValue(),
                                                        QJsonArray{"Escape"})));
        QTRY_VERIFY_WITH_TIMEOUT(DaemonShows("s1", "raw \\x1b[27u"),
                                 TIMEOUT_MS);
    }

    void PlainEscapeIsOneByteAndKeysAloneDoNotWaitForTheMode() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        // No paste, so no wait for mode 2004, which is off here: it answers.
        QVERIFY(window->Call("session.send", SendParams("s1", QJsonValue(),
                                                        QJsonArray{"Escape"})));
        QVERIFY(window->Call("session.send", SendParams("s1", QJsonValue(),
                                                        QJsonArray{"Enter"})));
        // Not an answer: line 5 shows the last input and its running total.
        QTRY_VERIFY_WITH_TIMEOUT(DaemonShows("s1", "input \\x1b\\x0d total=2"),
                                 TIMEOUT_MS);
    }

    void ASendIsAViewOfAWarmSession() {
        QVERIFY(Start({.Capacity = 2, .Pty = {}}));
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t first = window->Open("s1");
        const std::uint32_t second = window->Open("s2");
        QVERIFY(first && second);
        QCOMPARE(WarmList(*window), (QStringList{"fake/s2", "fake/s1"}));

        QVERIFY(window->Call("session.send", SendParams("s1", QJsonValue(),
                                                        QJsonArray{"Escape"})));
        QCOMPARE(WarmList(*window), (QStringList{"fake/s1", "fake/s2"}));

        // s2 was viewed the longest ago.
        QVERIFY(window->Open("s3"));
        QTRY_COMPARE_WITH_TIMEOUT(window->Closed.size(), 1, TIMEOUT_MS);
        QCOMPARE(window->Closed.at(0).value("reason"), QJsonValue("evicted"));
        QVERIFY(Channels_->Pool().Find(Key("s1")));
        QCOMPARE(Channels_->Pool().Find(Key("s2")), nullptr);
    }

    void AColdSessionWithAPasteIsAttachedAndWaitsForTheMode() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QFuture<rpc::Result> sent = window->Rpc.Request(
            "session.send", SendParams("s2", "cold", QJsonArray{"Enter"}));
        QTRY_VERIFY_WITH_TIMEOUT(Channels_->Pool().Find(Key("s2")) != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(!sent.isFinished());
        QTRY_VERIFY_WITH_TIMEOUT(DaemonShows("s2", "answers da1=1 cpr=1"),
                                 TIMEOUT_MS);
        Channels_->Pool().Find(Key("s2"))->Write("p");
        QVERIFY(WaitFor(sent));
        QVERIFY2(sent.result(), qPrintable(Why(sent.result())));
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s2", "raw \\x1b[200~cold\\x1b[201~\\x0d"), TIMEOUT_MS);
        // The session started at the default size.
        QCOMPARE(Channels_->Pool().Find(Key("s2"))->Size().Columns,
                 quint16(80));
    }

    void KeysAloneNeverStartAColdSession() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const rpc::Result sent =
            window->Call("session.send",
                         SendParams("s1", QJsonValue(), QJsonArray{"Escape"}));
        QVERIFY(!sent);
        QCOMPARE(sent.error().Code, INTERNAL_ERROR);
        QCOMPARE(sent.error().Message, QString("session is not running"));
        QCOMPARE(Channels_->Pool().Count(), 0);
    }

    void AProgramThatNeverTurnsTheModeOnGetsNothingAndAnError() {
        QVERIFY(Start());
        // The limit under test: 10 s in the daemon, short here.
        Channels_->SetPasteReadyTimeout(200ms);
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        const rpc::Result sent = window->Call(
            "session.send", SendParams("s1", "hello", QJsonArray{"Enter"}));
        QVERIFY(!sent);
        QCOMPARE(sent.error().Code, INTERNAL_ERROR);
        QCOMPARE(sent.error().Message,
                 QString("session is not ready for input"));
        // q is answered after all that came before it was read: nothing else
        // was typed.
        window->Rpc.SendInput(channel, "q");
        QVERIFY(window->WaitDump(channel, "answers da1=2 cpr=2"));
        QVERIFY(!window->Dump(channel).contains("input "));
    }

    void ASessionThatEndsWhileTheSendWaitsIsAnError() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        const QFuture<rpc::Result> sent =
            window->Rpc.Request("session.send", SendParams("s1", "hello"));
        QVERIFY(window->Call("sessions.warm"));
        QVERIFY(!sent.isFinished());
        window->Rpc.SendInput(channel, "e");
        QVERIFY(WaitFor(sent));
        QVERIFY(!sent.result());
        QCOMPARE(sent.result().error().Code, INTERNAL_ERROR);
    }

    void KeysBehindAWaitingPasteGoAfterIt() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        const QFuture<rpc::Result> paste =
            window->Rpc.Request("session.send", SendParams("s1", "A"));
        // Taken by the daemon before the keys, which come on the same socket.
        QVERIFY(window->Call("sessions.warm"));
        const QFuture<rpc::Result> enter = window->Rpc.Request(
            "session.send",
            SendParams("s1", QJsonValue(), QJsonArray{"Enter"}));
        QVERIFY(window->Call("sessions.warm"));
        QVERIFY(!paste.isFinished() && !enter.isFinished());

        window->Rpc.SendInput(channel, "p");
        QVERIFY(WaitFor(paste) && WaitFor(enter));
        QVERIFY2(paste.result(), qPrintable(Why(paste.result())));
        QVERIFY2(enter.result(), qPrintable(Why(enter.result())));
        // The Enter is after the paste, not before the mode was on.
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "raw \\x1b[200~A\\x1b[201~\\x0d"), TIMEOUT_MS);
    }

    void ASessionThatEndsAnswersEverySendInItsQueue() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const std::uint32_t channel = window->Open("s1");
        QVERIFY(channel && window->WaitDump(channel, "answers da1=1 cpr=1"));
        const QFuture<rpc::Result> paste =
            window->Rpc.Request("session.send", SendParams("s1", "A"));
        QVERIFY(window->Call("sessions.warm"));
        const QFuture<rpc::Result> enter = window->Rpc.Request(
            "session.send",
            SendParams("s1", QJsonValue(), QJsonArray{"Enter"}));
        const QFuture<rpc::Result> second =
            window->Rpc.Request("session.send", SendParams("s1", "B"));
        QVERIFY(window->Call("sessions.warm"));
        QVERIFY(!enter.isFinished());

        window->Rpc.SendInput(channel, "e");
        QVERIFY(WaitFor(paste) && WaitFor(enter) && WaitFor(second));
        for (const QFuture<rpc::Result>& sent : {paste, enter, second}) {
            QVERIFY(!sent.result());
            QCOMPARE(sent.result().error().Code, INTERNAL_ERROR);
        }
    }

    void ASendToAShellIsInvalidParams() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString id = SpawnShell(*window, {"/bin/sh"});
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        QJsonObject params = SendParams(id, QJsonValue(), QJsonArray{"Enter"});
        params.insert("agent", "shell");
        const rpc::Result sent = window->Call("session.send", params);
        QVERIFY(!sent);
        QCOMPARE(sent.error().Code, INVALID_PARAMS);
    }

    void BadSendParamsAreInvalidParams() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const QString nul = QString("a") + QChar(0) + "b";
        for (const QJsonObject& params : {
                 QJsonObject{{"agent", "fake"}, {"session", "s1"}},
                 QJsonObject{{"agent", "fake"}, {"session", 1}, {"paste", "x"}},
                 QJsonObject{{"session", "s1"}, {"paste", "x"}},
                 QJsonObject{
                     {"agent", "fake"}, {"session", "s1"}, {"paste", 1}},
                 SendParams("s1", nul),
                 SendParams("s1", QString(256 * 1024 + 1, 'x')),
                 SendParams("s1", QJsonValue(), QJsonArray{"Tab"}),
                 SendParams("s1", QJsonValue(), QJsonArray{1}),
                 SendParams("s1", QJsonValue(), QJsonArray()),
                 QJsonObject{
                     {"agent", "fake"}, {"session", "s1"}, {"keys", "Enter"}},
                 QJsonObject{{"agent", "shell"},
                             {"session", "shell-1"},
                             {"paste", "x"}},
                 With(EnterWhenShown("x"), "paste", "x"),
                 With(EnterWhenShown("x"), "keys", QJsonArray{"Enter"}),
                 With(EnterWhenShown("x"), "whenShown", "x"),
                 With(EnterWhenShown("x"), "whenShown",
                      QJsonObject{{"text", "x"}}),
                 EnterWhenShown(""),
                 EnterWhenShown("   "),
                 EnterWhenShown(QString(257, 'x')),
                 // 129 two-byte characters: the limit is in bytes.
                 EnterWhenShown(QString(129, QChar(0x00e9))),
                 EnterWhenShown("a\nb"),
                 EnterWhenShown("a\tb"),
                 EnterWhenShown(QString("a") + QChar(0x9b) + "b"),
                 EnterWhenShown(1),
             }) {
            const rpc::Result sent = window->Call("session.send", params);
            QVERIFY2(!sent, qPrintable(QJsonDocument(params).toJson()));
            QCOMPARE(sent.error().Code, INVALID_PARAMS);
        }
        QCOMPARE(Channels_->Pool().Count(), 0);
    }

    void AnAdapterThatCannotAttachFailsTheSendLikeAnOpen() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        const auto sendTo = [&](const QString& agent, const QString& session) {
            QJsonObject params = SendParams(session, "x");
            params.insert("agent", agent);
            return window->Call("session.send", params);
        };
        const rpc::Result none = sendTo("fake", "null");
        QVERIFY(!none);
        QCOMPARE(none.error().Code, INVALID_PARAMS);
        const rpc::Result broken = sendTo("fake", "broken");
        QVERIFY(!broken);
        QCOMPARE(broken.error().Code, 5);
        const rpc::Result missing = sendTo("fake", "missing");
        QVERIFY(!missing);
        QCOMPARE(missing.error().Code, INTERNAL_ERROR);
        const rpc::Result unknown = sendTo("nobody", "s1");
        QVERIFY(!unknown);
        QCOMPARE(unknown.error().Code, INVALID_PARAMS);
        QCOMPARE(Channels_->Pool().Count(), 0);
    }

    void ABackendSendsToItsOwnAgentsOnly() {
        QVERIFY(WritePlugin() && WriteForeignPlugin());
        Server_ = std::make_unique<Server>();
        QVERIFY(Server_->Listen(SocketPath()));
        Host_ = std::make_unique<PluginHost>(
            *Server_, BackendOptions{.FirstRestartDelay = 10ms,
                                     .MaxRestartDelay = 10ms,
                                     .MaxRestarts = 5,
                                     .StableRun = 60s,
                                     .StopTimeout = 1s});
        Host_->Load({PluginsPath()});
        Channels_ = std::make_unique<SessionChannels>(*Server_, *Host_);
        Window* window = Connect();
        QVERIFY(window && OpenReadyForPaste(window));

        QVERIFY(BackendSends(1, SendParams("s1", "mine", QJsonArray{"Enter"})));
        const QJsonObject own = BackendAnswerTo(1);
        QVERIFY2(own.contains("result") && own.value("result").isNull(),
                 qPrintable(QJsonDocument(own).toJson()));
        QTRY_VERIFY_WITH_TIMEOUT(
            DaemonShows("s1", "raw \\x1b[200~mine\\x1b[201~\\x0d"), TIMEOUT_MS);

        // An agent of the other plugin, an unknown one and a shell are refused
        // and nothing starts.
        QJsonObject foreign = SendParams("s1", "x");
        foreign.insert("agent", "foreign");
        QJsonObject shell = SendParams("shell-1", "x");
        shell.insert("agent", "shell");
        QJsonObject nobody = SendParams("s1", "x");
        nobody.insert("agent", "nobody");
        int id = 1;
        for (const QJsonObject& params : {foreign, shell, nobody}) {
            QVERIFY(BackendSends(++id, params));
            const QJsonObject refused = BackendAnswerTo(id);
            QCOMPARE(refused.value("error").toObject().value("code").toInt(),
                     INVALID_PARAMS);
        }
        QCOMPARE(Channels_->Pool().Count(), 1);
    }

    void WithoutTheChannelsTheMethodsFail() {
        QVERIFY(Start());
        Window* window = Connect();
        QVERIFY(window);
        Channels_.reset();
        const rpc::Result opened =
            window->OpenWith(QJsonObject{{"agent", "fake"}, {"session", "s1"}});
        QVERIFY(!opened);
        QCOMPARE(opened.error().Code, INTERNAL_ERROR);
        const rpc::Result closed =
            window->Call("session.close", QJsonObject{{"channel", 1}});
        QVERIFY(!closed);
        QCOMPARE(closed.error().Code, INTERNAL_ERROR);
    }
};

QTEST_GUILESS_MAIN(SessionChannelsTest)
#include "session_channels_test.moc"
