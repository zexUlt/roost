// The window's IO thread against the real roostd with the real Claude plugin,
// behind a fake `claude` whose `attach` runs fake_tui: what the terminal of an
// opened session shows, that input and a resize reach the PTY, that output is
// written in the IO thread and its signal is coalesced, and that stopping with
// work in flight neither crashes nor hangs.

#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <signal.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "core/frame.hpp"
#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "core/version.hpp"
#include "helpers/process_lifeline.hpp"
#include "terminal/io_thread.hpp"

using namespace roost;
using roost::testing::ProcessLifeline;
using roost::testing::RelayStandardError;

namespace {

constexpr int TIMEOUT_MS = 10000;
// The history of shells that the tests ask for: not the default.
constexpr int SHELL_LINES = 100000;
constexpr const char* SESSION_ID = "bg-1b2c3d4e";
constexpr quint16 COLUMNS = 80;
constexpr quint16 ROWS = 24;
// Each query answered once; a digit after the 1 would be more than once.
const QRegularExpression ANSWERED_ONCE(
    QStringLiteral(R"(answers da1=1 cpr=1(?!\d))"));
const QRegularExpression ANSWER_COUNT(QStringLiteral(R"(answers da1=(\d+))"));

// A fake `claude`, steered by the files next to it: agents.json is what
// `agents` prints, and `attach <id>` runs fake_tui.
constexpr const char* FAKE_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents) cat "$dir/agents.json" ;;
attach) exec "$dir/fake_tui" ;;
*) exit 2 ;;
esac
)sh";

// Whether a roostd, perhaps still starting, answers hello at the path.
bool Greets(const QString& socketPath) {
    const QDeadlineTimer deadline(TIMEOUT_MS);
    while (!deadline.hasExpired()) {
        RpcClient client;
        QFuture<rpc::Result> hello = client.Connect(socketPath);
        if (QTest::qWaitFor([&] { return hello.isFinished(); }, TIMEOUT_MS) &&
            hello.result()) {
            return true;
        }
        QTest::qWait(20);
    }
    return false;
}

template <typename TValue>
bool WaitFor(const QFuture<TValue>& future, int timeoutMs = TIMEOUT_MS) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<TValue> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

// The error to show when a result is missing. QVERIFY2 computes its message
// before the check, so it must not call error() on a value.
QString Why(const rpc::Result& result) {
    return result ? QString() : result.error().Message;
}

QString Why(const OpenResult& result) {
    return result ? QString() : result.error().Message;
}

// What the terminal shows, as the VT sequences that rebuild it.
QString Screen(const OpenedSession& opened) {
    const auto lock = opened.Session->Lock();
    return QString::fromUtf8(
        opened.Session->Dump(lock).value_or("dump failed"));
}

// Probes the terminal width through its dump: moves the cursor to column 999,
// where it clamps to the last column, and returns the dump, which carries the
// cursor position.
QString ProbeColumn(const OpenedSession& opened) {
    const auto lock = opened.Session->Lock();
    opened.Session->Write(lock, "\x1b[1;999H");
    return QString::fromUtf8(
        opened.Session->Dump(lock).value_or("dump failed"));
}

int AnswersSeen(const OpenedSession& opened) {
    const auto match = ANSWER_COUNT.match(Screen(opened));
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

// A stand-in for roostd that answers every request with a result that has only
// the version of this build, session.open with channel 7, and sends nothing
// else unless told to (SendOutput).
class AnswersOnlyServer : public QObject {
public:
    bool Listen(const QString& path) {
        Path_ = path;
        connect(&Server_, &QLocalServer::newConnection, this, [this] {
            Socket_ = Server_.nextPendingConnection();
            connect(Socket_, &QLocalSocket::readyRead, this,
                    [this] { OnReadable(); });
        });
        return Server_.listen(path);
    }

    const QString& Path() const { return Path_; }

    bool Answered(const QString& method) const {
        return Answered_.contains(method);
    }

    // A bus.event notification with this name, to the connected client.
    void SendEvent(const QString& name) {
        SendRpc(
            {{"method", "bus.event"}, {"params", QJsonObject{{"name", name}}}});
    }
    // The answer to the request with this id, which the test knows.
    void SendAnswer(const QJsonValue& id) {
        SendRpc({{"id", id}, {"result", QJsonObject{}}});
    }
    // The id of the last request received (OnReadable keeps it).
    QJsonValue LastId() const { return LastId_; }

    // An output frame for the channel, to the connected client.
    void SendOutput(std::uint32_t channel, const QByteArray& bytes) {
        Socket_->write(
            EncodeChannelFrame(EFrameKind::Output, channel, bytes).value());
    }

private:
    void SendRpc(QJsonObject message) {
        message.insert("jsonrpc", "2.0");
        Socket_->write(
            EncodeFrame(EFrameKind::Rpc,
                        QJsonDocument(message).toJson(QJsonDocument::Compact))
                .value());
        Socket_->waitForBytesWritten(TIMEOUT_MS);
    }

    void OnReadable() {
        Decoder_.Feed(Socket_->readAll());
        while (const auto frame = Decoder_.Next()) {
            if (frame->Kind != EFrameKind::Rpc) {
                continue;
            }
            const QJsonObject request =
                QJsonDocument::fromJson(frame->Body).object();
            const QString method = request.value("method").toString();
            if (method == QStringLiteral("held")) {
                LastId_ = request.value("id");
                continue;
            }
            const QJsonValue result =
                method == QStringLiteral("session.open")
                    ? QJsonValue(QJsonObject{{"channel", 7}})
                    : QJsonValue(QJsonObject{
                          {"roostd", QString::fromStdString(VersionString())}});
            const QJsonObject answer{{"jsonrpc", "2.0"},
                                     {"id", request.value("id")},
                                     {"result", result}};
            Socket_->write(
                EncodeFrame(EFrameKind::Rpc, QJsonDocument(answer).toJson(
                                                 QJsonDocument::Compact))
                    .value());
            Answered_ << method;
        }
    }

    QLocalServer Server_;
    QLocalSocket* Socket_ = nullptr;
    FrameDecoder Decoder_;
    QString Path_;
    QStringList Answered_;
    QJsonValue LastId_;
};

// Stops the process while alive and lets it go on at the end of the scope, so
// that a failing check does not leave a stopped daemon for cleanup to wait on.
class Paused {
public:
    explicit Paused(QProcess& process)
        : Pid_(static_cast<pid_t>(process.processId())) {
        ::kill(Pid_, SIGSTOP);
    }
    ~Paused() { Resume(); }
    Paused(const Paused&) = delete;
    Paused& operator=(const Paused&) = delete;

    void Resume() {
        if (Pid_ > 0) {
            ::kill(Pid_, SIGCONT);
            Pid_ = 0;
        }
    }

private:
    pid_t Pid_;
};

// Counts the Updated signals in the thread that emits them, so the count is
// exact at any moment and does not wait for the GUI event loop.
std::atomic<int>& CountUpdates(const IoThread& io, std::atomic<int>& counter) {
    QObject::connect(
        &io, &IoThread::Updated, &io, [&counter] { ++counter; },
        Qt::DirectConnection);
    return counter;
}

int Code(const rpc::Result& result) { return result ? 0 : result.error().Code; }

constexpr int CONNECTION_LOST =
    static_cast<int>(protocol::EErrorCode::ConnectionLost);
// How long to watch for something that must not happen.
constexpr int QUIET_MS = 500;

}  // namespace

class IoThreadTest : public QObject {
    Q_OBJECT

private:
    QString SocketPath() const { return Dir_->filePath("roostd.sock"); }

    // The fake claude with the fixture and fake_tui next to it.
    bool WriteFakeClaude() const {
        const QDir bin(Dir_->filePath("bin"));
        QFile script(bin.filePath("claude"));
        if (!bin.mkpath(".") || !script.open(QIODevice::WriteOnly) ||
            script.write(FAKE_CLAUDE) < 0 ||
            !script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                   QFile::ExeOwner)) {
            return false;
        }
        return QFile::copy(QStringLiteral(FIXTURES_DIR "/claude_agents.json"),
                           bin.filePath("agents.json")) &&
               QFile::link(FAKE_TUI_PATH, bin.filePath("fake_tui"));
    }

    bool LaunchDaemon() {
        if (!WriteFakeClaude()) {
            return false;
        }
        // The setting of the shells' history, as roostd reads it at start.
        QFile settings(Dir_->filePath("config/settings.json"));
        if (!QDir(Dir_->path()).mkpath("config") ||
            !settings.open(QIODevice::WriteOnly) ||
            settings.write(QJsonDocument(QJsonObject{{"shellScrollbackLines",
                                                      SHELL_LINES}})
                               .toJson()) < 0) {
            return false;
        }
        settings.close();
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert("ROOST_SOCKET", SocketPath());
        environment.insert("ROOST_CONFIG", Dir_->filePath("config"));
        environment.insert("ROOST_PLUGINS_PATH", ROOST_PLUGINS_DIR);
        environment.insert(
            "PATH", Dir_->filePath("bin") + u':' + environment.value("PATH"));
        Daemon_ = std::make_unique<QProcess>();
        Daemon_->setProcessEnvironment(environment);
        RelayStandardError(*Daemon_);
        if (!Lifeline_.Attach(*Daemon_)) {
            return false;
        }
        Daemon_->start(ROOSTD_PATH, {});
        return Daemon_->waitForStarted(TIMEOUT_MS) && Greets(SocketPath());
    }

    // The IO thread, connected to the daemon.
    std::unique_ptr<IoThread> ConnectedIo() {
        auto io = std::make_unique<IoThread>();
        const QFuture<rpc::Result> hello = io->Connect(SocketPath());
        if (!WaitFor(hello) || !hello.result()) {
            return nullptr;
        }
        return io;
    }

    // Opens the session and waits until its TUI has had its queries answered:
    // fake_tui reacts to a key only if the key arrives in a read of its own.
    // The result stays in the member; false if anything failed.
    bool OpenAndSettle(IoThread& io, const QString& session = SESSION_ID) {
        const QFuture<OpenResult> opening =
            io.Open("claude", session, COLUMNS, ROWS);
        if (!WaitFor(opening)) {
            return false;
        }
        const OpenResult& result = opening.result();
        if (!result) {
            qWarning("open failed: %s", qPrintable(Why(result)));
            return false;
        }
        Opened_ = *result;
        return QTest::qWaitFor(
            [&] { return Screen(Opened_).contains(ANSWERED_ONCE); },
            TIMEOUT_MS);
    }

    // shell.spawn with an explicit command; the id, or the error.
    static QString SpawnShell(IoThread& io, const QStringList& command) {
        const QFuture<rpc::Result> spawning = io.Request(
            "shell.spawn",
            QJsonObject{{"command", QJsonArray::fromStringList(command)}});
        if (!WaitFor(spawning)) {
            return "timed out";
        }
        const rpc::Result& spawned = spawning.result();
        return spawned ? spawned->toObject().value("id").toString()
                       : Why(spawned);
    }

    // The shell opened at the size of the window's terminal; an empty session
    // on failure.
    static OpenedSession OpenShell(IoThread& io, const QString& id) {
        const QFuture<OpenResult> opening = io.Open("shell", id, COLUMNS, ROWS);
        if (!WaitFor(opening, 4 * TIMEOUT_MS)) {
            qWarning("open timed out");
            return {};
        }
        const OpenResult& result = opening.result();
        if (!result) {
            qWarning("open failed: %s", qPrintable(Why(result)));
            return {};
        }
        return *result;
    }

    static std::size_t HistoryRows(const OpenedSession& opened) {
        const auto lock = opened.Session->Lock();
        return opened.Session->ScrollbackRows(lock);
    }

    // Lines that scroll off an 80x24 screen.
    static QByteArray FillLines(int count) {
        QByteArray bytes;
        for (int i = 0; i < count; ++i) {
            bytes += "line " + QByteArray::number(i) + "\r\n";
        }
        return bytes;
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    ProcessLifeline Lifeline_;
    std::unique_ptr<QProcess> Daemon_;
    OpenedSession Opened_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        Opened_ = {};
        QVERIFY(LaunchDaemon());
    }

    void cleanup() {
        Opened_ = {};
        if (Daemon_ && Daemon_->state() != QProcess::NotRunning) {
            QCOMPARE(::kill(static_cast<pid_t>(Daemon_->processId()), SIGTERM),
                     0);
            QVERIFY(Daemon_->waitForFinished(TIMEOUT_MS));
            QCOMPARE(Daemon_->exitStatus(), QProcess::NormalExit);
            QCOMPARE(Daemon_->exitCode(), 0);
        }
        Daemon_.reset();
    }

    void OpenGivesASessionThatShowsTheTui() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        const QFuture<OpenResult> opening =
            io->Open("claude", SESSION_ID, COLUMNS, ROWS);
        QVERIFY(WaitFor(opening));
        const OpenResult& result = opening.result();
        QVERIFY2(result, qPrintable(Why(result)));
        QVERIFY(result->Channel > 0);
        QVERIFY(result->Session);

        QTRY_VERIFY_WITH_TIMEOUT(Screen(*result).contains("fake tui cwd=") &&
                                     Screen(*result).contains(ANSWERED_ONCE),
                                 TIMEOUT_MS);
    }

    void InputReachesTheTuiAndItsEchoIsDrawn() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(OpenAndSettle(*io));

        io->SendInput(Opened_.Channel, "hello");
        QTRY_VERIFY_WITH_TIMEOUT(
            Screen(Opened_).contains("input hello total=5"), TIMEOUT_MS);
    }

    void AResizeReachesThePtyAndTheLocalTerminal() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(OpenAndSettle(*io));
        // The cursor sent past the right edge stops at the last column.
        QVERIFY(ProbeColumn(Opened_).endsWith("\x1b[1;80H\x1b[0m"));

        const QFuture<rpc::Result> resizing =
            io->Resize(Opened_.Channel, 100, 30);
        QVERIFY(WaitFor(resizing));
        const rpc::Result& resized = resizing.result();
        QVERIFY2(resized, qPrintable(Why(resized)));
        QVERIFY(ProbeColumn(Opened_).endsWith("\x1b[1;100H\x1b[0m"));
        QTRY_VERIFY_WITH_TIMEOUT(Screen(Opened_).contains("size 100x30"),
                                 TIMEOUT_MS);
    }

    void ClosedArrivesWhenTheTuiExits() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::vector<std::pair<std::uint32_t, QString>> closed;
        connect(io.get(), &IoThread::Closed, this,
                [&closed](std::uint32_t channel, const QString& reason) {
                    closed.emplace_back(channel, reason);
                });
        QVERIFY(OpenAndSettle(*io));

        io->SendInput(Opened_.Channel, "x");
        QTRY_VERIFY_WITH_TIMEOUT(!closed.empty(), TIMEOUT_MS);
        QCOMPARE(closed.front().first, Opened_.Channel);
        QCOMPARE(closed.front().second, QStringLiteral("exited with code 0"));
    }

    void OutputIsWrittenInTheIoThread() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::atomic<QThread*> updatedIn{nullptr};
        // Direct: the slot runs in the thread that emits.
        connect(
            io.get(), &IoThread::Updated, this,
            [&updatedIn] { updatedIn = QThread::currentThread(); },
            Qt::DirectConnection);
        QVERIFY(OpenAndSettle(*io));
        io->AcknowledgeUpdate(Opened_.Channel);
        updatedIn = nullptr;

        io->SendInput(Opened_.Channel, "q");
        QTRY_VERIFY_WITH_TIMEOUT(updatedIn.load() != nullptr, TIMEOUT_MS);
        QVERIFY(updatedIn.load() != QThread::currentThread());
        QCOMPARE(updatedIn.load()->objectName(), QStringLiteral("roost-io"));
    }

    void UpdatedIsCoalescedUntilAcknowledged() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::atomic<int> updates{0};
        CountUpdates(*io, updates);
        QVERIFY(OpenAndSettle(*io));
        io->AcknowledgeUpdate(Opened_.Channel);
        const int before = AnswersSeen(Opened_);

        // Each q makes the TUI ask again and redraw: many output frames.
        constexpr int keys = 20;
        for (int i = 0; i < keys; ++i) {
            io->SendInput(Opened_.Channel, "q");
            QTRY_VERIFY_WITH_TIMEOUT(AnswersSeen(Opened_) >= before + i + 1,
                                     TIMEOUT_MS);
        }
        QCOMPARE(updates.load(), 1);

        io->AcknowledgeUpdate(Opened_.Channel);
        io->SendInput(Opened_.Channel, "q");
        QTRY_COMPARE_WITH_TIMEOUT(updates.load(), 2, TIMEOUT_MS);
    }

    void OutputRightAfterOpenRaisesNoUpdatedUntilTheFirstAcknowledge() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::atomic<int> updates{0};
        CountUpdates(*io, updates);
        // The TUI's first output (its queries answered) lands after Open.
        QVERIFY(OpenAndSettle(*io));
        QCOMPARE(updates.load(), 0);

        io->AcknowledgeUpdate(Opened_.Channel);
        io->SendInput(Opened_.Channel, "q");
        QTRY_COMPARE_WITH_TIMEOUT(updates.load(), 1, TIMEOUT_MS);
    }

    void ClosingAChannelDetachesItsTerminal() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::atomic<int> updates{0};
        CountUpdates(*io, updates);
        QVERIFY(OpenAndSettle(*io));
        io->AcknowledgeUpdate(Opened_.Channel);

        const QFuture<rpc::Result> closing = io->Close(Opened_.Channel);
        QVERIFY(WaitFor(closing));
        const rpc::Result& closed = closing.result();
        QVERIFY2(closed, qPrintable(Why(closed)));

        const QString before = Screen(Opened_);
        io->SendInput(Opened_.Channel, "hello");
        // Proves that nothing happens: a fixed window.
        QTest::qWait(QUIET_MS);
        QCOMPARE(Screen(Opened_), before);
        QVERIFY(!Screen(Opened_).contains("input hello"));
        QCOMPARE(updates.load(), 0);
    }

    void AResizeRaisesUpdated() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        std::atomic<int> updates{0};
        CountUpdates(*io, updates);
        QVERIFY(OpenAndSettle(*io));
        io->AcknowledgeUpdate(Opened_.Channel);
        QCOMPARE(updates.load(), 0);

        // The size stays the same, so the TUI gets no SIGWINCH and draws
        // nothing: the only source of Updated is the resize itself.
        const QFuture<rpc::Result> resizing =
            io->Resize(Opened_.Channel, COLUMNS, ROWS);
        QVERIFY(WaitFor(resizing));
        const rpc::Result& resized = resizing.result();
        QVERIFY2(resized, qPrintable(Why(resized)));
        QCOMPARE(updates.load(), 1);
    }

    void AResizeOutOfRangeFailsWithoutReachingThePty() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(OpenAndSettle(*io));
        QVERIFY(Screen(Opened_).contains("size 80x24"));

        // A stopped daemon answers nothing: a request that was sent would
        // stay pending, one that failed up front finishes at once.
        {
            const Paused paused(*Daemon_);
            for (const auto& [columns, rows] :
                 {std::pair<quint16, quint16>{0, ROWS},
                  {COLUMNS, 0},
                  {2001, ROWS},
                  {COLUMNS, 2001}}) {
                const QFuture<rpc::Result> resizing =
                    io->Resize(Opened_.Channel, columns, rows);
                QVERIFY2(
                    WaitFor(resizing, 1000),
                    qPrintable(QStringLiteral("%1x%2").arg(columns).arg(rows)));
                QCOMPARE(Code(resizing.result()),
                         static_cast<int>(rpc::EErrorCode::InvalidParams));
            }
        }
        QVERIFY(ProbeColumn(Opened_).endsWith("\x1b[1;80H\x1b[0m"));
        // The PTY kept its size: a later redraw would show a new one.
        io->SendInput(Opened_.Channel, "q");
        QTRY_VERIFY_WITH_TIMEOUT(AnswersSeen(Opened_) >= 2, TIMEOUT_MS);
        QVERIFY(Screen(Opened_).contains("size 80x24"));
    }

    void StopFailsAnOpenWaitingForItsSnapshotWithConnectionLost() {
        // The real roostd sends the snapshot in the same pass as the answer,
        // so the window in which an Open waits for it cannot be held there: a
        // stand-in answers session.open and never sends the snapshot.
        AnswersOnlyServer server;
        QVERIFY(server.Listen(Dir_->filePath("fake.sock")));
        IoThread io;
        const QFuture<rpc::Result> hello = io.Connect(server.Path());
        QVERIFY(WaitFor(hello));
        QVERIFY(hello.result());

        const QFuture<OpenResult> opening =
            io.Open("claude", SESSION_ID, COLUMNS, ROWS);
        QTRY_VERIFY_WITH_TIMEOUT(server.Answered("session.open"), TIMEOUT_MS);
        // The answer has been sent; give the IO thread time to process it.
        QTest::qWait(QUIET_MS);
        QVERIFY(!opening.isFinished());

        io.Stop();
        QTRY_VERIFY_WITH_TIMEOUT(opening.isFinished(), TIMEOUT_MS);
        QCOMPARE(opening.resultCount(), 1);
        const OpenResult& result = opening.result();
        QVERIFY(!result);
        QCOMPARE(result.error().Code, CONNECTION_LOST);
    }

    // The tail of a closed channel is expected and needs no action: it is
    // not a warning, however many chunks come (each would count in the
    // window's log counter).
    void OutputForAChannelWithoutASessionIsNotAWarning() {
        AnswersOnlyServer server;
        QVERIFY(server.Listen(Dir_->filePath("fake.sock")));
        IoThread io;
        const QFuture<rpc::Result> hello = io.Connect(server.Path());
        QVERIFY(WaitFor(hello));
        QVERIFY(hello.result());

        QTest::failOnWarning();
        server.SendOutput(99, "tail");
        server.SendOutput(99, "tail");
        // The answer comes after both frames on the same socket, and the IO
        // thread takes them in that order.
        const QFuture<rpc::Result> barrier = io.Request("barrier", {});
        QVERIFY(WaitFor(barrier));
        QVERIFY(barrier.result());
    }

    // The daemon sends an event, the answer of a request and another event; the
    // GUI thread is held until the IO thread has taken all three, then it
    // attaches the continuation to what is a finished answer on trunk. The
    // event that came first must be applied before the continuation runs.
    void AnswerDoesNotOvertakeAnEventBeforeIt() {
        AnswersOnlyServer server;
        QVERIFY(server.Listen(Dir_->filePath("fake.sock")));
        IoThread io;
        const QFuture<rpc::Result> hello = io.Connect(server.Path());
        QVERIFY(WaitFor(hello));

        std::atomic<int> events = 0;
        connect(
            &io, &IoThread::Notified, &io,
            [&events](const QString&, const QJsonValue& params,
                      const QByteArray&) {
                if (params.toObject().value("name").toString() == "last") {
                    ++events;
                }
            },
            Qt::DirectConnection);
        QStringList order;
        connect(&io, &IoThread::Notified, this,
                [&order](const QString&, const QJsonValue& params,
                         const QByteArray&) {
                    order << params.toObject().value("name").toString();
                });

        QFuture<rpc::Result> answer = io.Request("held", {});
        QTRY_VERIFY_WITH_TIMEOUT(server.LastId().isDouble(), TIMEOUT_MS);
        server.SendEvent("before");
        server.SendAnswer(server.LastId());
        server.SendEvent("last");
        // The seam: the GUI thread does not run its queue until the IO thread
        // has taken the event behind the answer, so the answer has been
        // handled by then.
        const QDeadlineTimer deadline(TIMEOUT_MS);
        while (events == 0 && !deadline.hasExpired()) {
            QThread::yieldCurrentThread();
        }
        QVERIFY(events > 0);
        answer.then(this, [&order](rpc::Result) { order << "answer"; });
        QTRY_COMPARE_WITH_TIMEOUT(order.size(), 3, TIMEOUT_MS);
        QCOMPARE(order, (QStringList{"before", "answer", "last"}));
    }

    void RoostdGoingAwayEmitsDisconnectedAndFailsPendingFutures() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(OpenAndSettle(*io));
        QStringList disconnected;
        connect(
            io.get(), &IoThread::Disconnected, this,
            [&disconnected](const QString& reason) { disconnected << reason; });

        QFuture<rpc::Result> resizing;
        QFuture<OpenResult> opening;
        {
            // Both requests stay unanswered until the daemon is gone.
            const Paused paused(*Daemon_);
            resizing = io->Resize(Opened_.Channel, 100, 30);
            opening = io->Open("claude", "bg-0a1b2c3d", COLUMNS, ROWS);
            QVERIFY(!WaitFor(resizing, 200));
            Daemon_->kill();
        }
        QVERIFY(Daemon_->waitForFinished(TIMEOUT_MS));
        QVERIFY(WaitFor(resizing));
        QVERIFY(WaitFor(opening));
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, TIMEOUT_MS);
        QCOMPARE(Code(resizing.result()), CONNECTION_LOST);
        QVERIFY(!opening.result());
        QCOMPARE(opening.result().error().Code, CONNECTION_LOST);
    }

    void DestroyingWithAChannelAndPendingRequestsNeitherCrashesNorHangs() {
        QFuture<OpenResult> opening;
        QFuture<rpc::Result> resizing;
        {
            const auto io = ConnectedIo();
            QVERIFY(io);
            QVERIFY(OpenAndSettle(*io));
            opening = io->Open("claude", "bg-0a1b2c3d", COLUMNS, ROWS);
            resizing = io->Resize(Opened_.Channel, 100, 30);
            io->SendInput(Opened_.Channel, "q");
        }
        // The futures are finished: with the answer that came first, or
        // cancelled if the answer was still queued for the GUI thread.
        QVERIFY(opening.isFinished());
        QVERIFY(resizing.isFinished());
        QVERIFY(opening.resultCount() == 1 || opening.isCanceled());
        QVERIFY(resizing.resultCount() == 1 || resizing.isCanceled());

        // A stopped thread answers at once, and fails.
        IoThread stopped;
        stopped.Stop();
        const QFuture<rpc::Result> late = stopped.Connect(SocketPath());
        QVERIFY(late.isFinished());
        QVERIFY(!late.result());
    }

    // A call fails at once when not connected, and its answer is queued for
    // the GUI thread. An owner holding the IoThread as its last-destroyed
    // member (the Api does) must not see the continuation run while it is
    // being destroyed: Stop runs after the call was handled, so the answer is
    // already queued when the owner goes away.
    void ContinuationDoesNotRunInAnOwnerBeingDestroyed() {
        struct Owner : QObject {
            IoThread Io;
        };
        bool ran = false;
        {
            Owner owner;
            owner.Io.Request(QStringLiteral("plugins.list"))
                .then(&owner, [&ran](const rpc::Result&) { ran = true; });
        }
        QVERIFY(!ran);
    }

    // The history of a shell (settings.shellScrollbackLines), end to end: a
    // real roostd, an explicit command that prints the lines (never $SHELL),
    // and the window's copy of the terminal.
    void AShellKeepsAHundredThousandLinesOfHistory() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        io->SetShellScrollback(SHELL_LINES);
        const QString done = Dir_->filePath("printed");
        const QString id = SpawnShell(
            *io,
            {"/bin/sh", "-c", "seq 1 100000; echo > '" + done + "'; exec cat"});
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(done), TIMEOUT_MS);

        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        // The screen holds the last lines: the rest is history, the first
        // line of the output at its top.
        QCOMPARE_GE(HistoryRows(shell), 99000U);
        // The numbers only rise, so this can be nowhere but at the top.
        QVERIFY(Screen(shell).contains("1\r\n2\r\n3\r\n4\r\n"));
        // New output prunes the window's copy to its own limit: the history
        // stays only if the copy has the shell's.
        io->SendInput(shell.Channel, FillLines(3000) + "endmark\n");
        QTRY_VERIFY_WITH_TIMEOUT(Screen(shell).contains("endmark"), TIMEOUT_MS);
        QCOMPARE_GE(HistoryRows(shell), 99000U);
    }

    void AnAgentSessionKeepsTheLibraryLimit() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(OpenAndSettle(*io));
        io->SetShellScrollback(SHELL_LINES);
        // Behind the setting in the queue of the IO thread.
        const QFuture<rpc::Result> barrier = io->Request("barrier", {});
        QVERIFY(WaitFor(barrier));
        const auto lock = Opened_.Session->Lock();
        Opened_.Session->Write(lock, FillLines(5000));
        QCOMPARE_LT(Opened_.Session->ScrollbackRows(lock), 2000U);
    }

    // A shell that has printed its 100,000 lines and sits idle: nothing more
    // arrives after the open. An id that does not start with "shell-" is the
    // error.
    QString SpawnPrintedShell(IoThread& io) {
        const QString done = Dir_->filePath("printed");
        const QString id = SpawnShell(
            io,
            {"/bin/sh", "-c", "seq 1 100000; echo > '" + done + "'; exec cat"});
        if (id.startsWith("shell-") &&
            !QTest::qWaitFor([&] { return QFile::exists(done); }, TIMEOUT_MS)) {
            return "the shell printed nothing";
        }
        return id;
    }

    // Changes settings.shellScrollbackLines of the running daemon, as the
    // settings window does; the answer comes after roostd has applied it.
    static bool PatchScrollback(IoThread& io, int lines) {
        const QFuture<rpc::Result> patching = io.Request(
            "store.patch",
            QJsonObject{
                {"plugin", "settings"},
                {"patch", QJsonObject{{"shellScrollbackLines", lines}}}});
        return WaitFor(patching) && patching.result();
    }

    void ALowerLimitCutsTheHistoryOfAnOpenShell() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        const QString id = SpawnPrintedShell(*io);
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        QCOMPARE_GE(HistoryRows(shell), 99000U);
        // The frame and the scroll bar follow the new limit.
        io->AcknowledgeUpdate(shell.Channel);
        QSignalSpy updated(io.get(), &IoThread::Updated);
        io->SetShellScrollback(50000);
        QTRY_VERIFY_WITH_TIMEOUT(HistoryRows(shell) < 51000U, TIMEOUT_MS);
        QCOMPARE_GE(HistoryRows(shell), 49000U);
        QTRY_VERIFY_WITH_TIMEOUT(!updated.isEmpty(), TIMEOUT_MS);
    }

    void AShellOpenedAfterTheLimitChangedGetsTheNewLimit() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        const QString id = SpawnPrintedShell(*io);
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        // roostd's terminal has 100,000; the window's copy is made from its
        // snapshot, and the window's setting has changed by then.
        io->SetShellScrollback(50000);
        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        QCOMPARE_LT(HistoryRows(shell), 51000U);
        QCOMPARE_GE(HistoryRows(shell), 49000U);
    }

    void ASettingsChangeReachesAShellThatIsOpenInTheDaemon() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        const QString id = SpawnPrintedShell(*io);
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        QVERIFY(PatchScrollback(*io, 50000));
        // The window never set its own limit: what it gets is the daemon's.
        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        QCOMPARE_LT(HistoryRows(shell), 51000U);
        QCOMPARE_GE(HistoryRows(shell), 49000U);
    }

    void ASettingsChangeReachesAShellSpawnedAfterIt() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        QVERIFY(PatchScrollback(*io, 50000));
        const QString id = SpawnPrintedShell(*io);
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        QCOMPARE_LT(HistoryRows(shell), 51000U);
        QCOMPARE_GE(HistoryRows(shell), 49000U);
    }

    void ASnapshotLargerThanAFrameIsCutToFit() {
        const auto io = ConnectedIo();
        QVERIFY(io);
        io->SetShellScrollback(SHELL_LINES);
        // Lines of forty cells that each have a colour of their own, and no
        // two lines alike: the snapshot of this history is over a frame
        // (16 MiB).
        const QString done = Dir_->filePath("printed");
        const QString id = SpawnShell(
            *io,
            {"/usr/bin/awk",
             "BEGIN { for (i = 0; i < 100000; ++i) { s = \"\"; "
             "for (j = 0; j < 40; ++j) s = s sprintf("
             "\"\\033[38;2;%d;%d;%dmab\", i % 256, j * 6, int(i / 256)); "
             "print s } print \"x\" > \"" +
                 done + "\"; close(\"" + done + "\"); system(\"exec cat\") }"});
        QVERIFY2(id.startsWith("shell-"), qPrintable(id));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(done), 4 * TIMEOUT_MS);

        const OpenedSession shell = OpenShell(*io, id);
        QVERIFY(shell.Session);
        const std::size_t rows = HistoryRows(shell);
        // Some history stays, and less than was printed.
        QCOMPARE_GT(rows, 1000U);
        QCOMPARE_LT(rows, 99000U);
    }
};

QTEST_GUILESS_MAIN(IoThreadTest)
#include "io_thread_test.moc"
