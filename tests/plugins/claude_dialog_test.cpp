// The dialogs of a Claude session in the chat (design.md §7, "Диалоги в чате",
// ADR 016): the real roost-claude-hook helper, a test that stands in for
// roostd on a socket and passes the helper's commands.run to the real
// claude-adapter over stdio, a fake `claude` (listing and `plugin` commands)
// and fake_acp_adapter as the installed chat adapter. The home, the config of
// Claude Code and the data directory are temporary; the real `claude` never
// runs.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <map>
#include <memory>

#include "claude/backend/chat_runtime.hpp"
#include "core/frame.hpp"
#include "core/protocol.hpp"
#include "core/version.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 15000;
const QString SID1 = QStringLiteral("11111111-1111-4111-8111-111111111111");
const QString VERSION = QStringLiteral("9.9.9");
const QByteArray SHA(64, 'a');

struct BusEvent {
    QString Name;
    QJsonObject Payload;
};

QJsonObject Entry(const QString& state, const QString& waitingFor = {}) {
    QJsonObject entry{{"kind", "background"}, {"id", "s1"},
                      {"name", "s1"},         {"state", state},
                      {"cwd", "/work/p1"},    {"sessionId", SID1}};
    if (!waitingFor.isEmpty()) {
        entry.insert("waitingFor", waitingFor);
    }
    return entry;
}

QJsonObject Request(const QString& tool, const QJsonObject& input,
                    const QJsonArray& suggestions = {}) {
    QJsonObject request{{"session_id", SID1},
                        {"hook_event_name", "PermissionRequest"},
                        {"tool_name", tool},
                        {"tool_input", input}};
    if (!suggestions.isEmpty()) {
        request.insert("permission_suggestions", suggestions);
    }
    return request;
}

const QJsonArray SUGGESTIONS{QJsonObject{
    {"type", "addRules"},
    {"behavior", "allow"},
    {"destination", "localSettings"},
    {"rules", QJsonArray{QJsonObject{{"toolName", "Bash"},
                                     {"ruleContent", "npm test:*"}}}}}};

// The adapter over stdio, the test as its roostd.
class Backend : public QObject {
public:
    QList<BusEvent> Events;
    std::function<void(qint64, const QJsonObject&)> OnResponse;

    Backend() {
        connect(&Process_, &QProcess::readyReadStandardOutput, this,
                [this] { OnOutput(); });
    }
    ~Backend() override { Stop(); }

    bool Start(const QString& root, const QStringList& flags) {
        QProcessEnvironment environment;
        environment.insert("ROOST_DATA", root + "/data");
        environment.insert("ROOST_CLAUDE_ACP_PIN", root + "/pin.json");
        environment.insert("HOME", root + "/home");
        environment.insert("PATH", root + "/home/bin:/usr/bin:/bin");
        environment.insert("CLAUDE_CONFIG_DIR", root + "/config");
        Process_.setProcessEnvironment(environment);
        Process_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        Process_.start(CLAUDE_ADAPTER_PATH,
                       QStringList{"--acp-lock-poll-ms", "50", "--jobs-dir",
                                   root + "/home/jobs", "--poll-ms", "100"} +
                           flags);
        return Process_.waitForStarted(TIMEOUT_MS);
    }
    void Stop() {
        if (Process_.state() == QProcess::NotRunning) {
            return;
        }
        Process_.closeWriteChannel();
        if (!Process_.waitForFinished(TIMEOUT_MS)) {
            Process_.kill();
            Process_.waitForFinished(TIMEOUT_MS);
        }
    }
    qint64 Send(const QString& command, const QJsonValue& args) {
        const qint64 id = NextId_++;
        Write({{"jsonrpc", "2.0"},
               {"id", id},
               {"method", "commands.run"},
               {"params", QJsonObject{{"command", command}, {"args", args}}}});
        return id;
    }
    QJsonObject Run(const QString& command, const QJsonValue& args) {
        const qint64 id = Send(command, args);
        return QTest::qWaitFor([&] { return Responses_.contains(id); },
                               TIMEOUT_MS)
                   ? Responses_.take(id)
                   : QJsonObject{{"timeout", true}};
    }
    // The dialog of the last status event of s1, empty if it has none.
    QJsonObject Dialog() const {
        for (auto it = Events.crbegin(); it != Events.crend(); ++it) {
            if (it->Name == "claude.chat.s1.status") {
                return it->Payload.value("dialog").toObject();
            }
        }
        return {};
    }
    bool HasStatus() const {
        for (const BusEvent& event : Events) {
            if (event.Name == "claude.chat.s1.status") {
                return true;
            }
        }
        return false;
    }

private:
    void Write(const QJsonObject& message) {
        Process_.write(QJsonDocument(message).toJson(QJsonDocument::Compact) +
                       '\n');
    }
    void OnOutput() {
        Buffer_.append(Process_.readAllStandardOutput());
        for (qsizetype end = Buffer_.indexOf('\n'); end >= 0;
             end = Buffer_.indexOf('\n')) {
            const QJsonObject message =
                QJsonDocument::fromJson(Buffer_.first(end)).object();
            Buffer_.remove(0, end + 1);
            OnMessage(message);
        }
    }
    void OnMessage(const QJsonObject& message) {
        const QString method = message.value("method").toString();
        const QJsonValue id = message.value("id");
        const QJsonObject params = message.value("params").toObject();
        const auto answer = [&](const QJsonValue& result) {
            Write({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
        };
        if (method.isEmpty()) {
            if (OnResponse) {
                OnResponse(id.toInteger(), message);
            }
            Responses_.insert(id.toInteger(), message);
        } else if (method == "bus.subscribe") {
            answer(QJsonObject{{"subscription", "s1"}});
        } else if (method == "store.get") {
            answer(QJsonObject{
                {"document", QJsonObject{{"chatAdapter", "allowed"}}}});
        } else if (method == "store.patch") {
            answer(QJsonValue());
        } else if (method == "bus.publish") {
            Events.append({params.value("name").toString(),
                           params.value("payload").toObject()});
        }
    }

    QProcess Process_;
    QByteArray Buffer_;
    QHash<qint64, QJsonObject> Responses_;
    qint64 NextId_ = 1;
};

// What roostd is to the helper: hello, then commands.run passed to the adapter
// and answered when the adapter answers.
class FakeRoostd : public QObject {
public:
    explicit FakeRoostd(Backend& backend) : Backend_(backend) {
        connect(&Server_, &QLocalServer::newConnection, this, [this] {
            QLocalSocket* socket = Server_.nextPendingConnection();
            connect(socket, &QLocalSocket::readyRead, this,
                    [this, socket] { OnReadyRead(socket); });
        });
        Backend_.OnResponse = [this](qint64 id, const QJsonObject& message) {
            const auto it = Waiting_.find(id);
            if (it == Waiting_.end()) {
                return;
            }
            QJsonObject answer = message;
            answer.insert("id", it->second.second);
            it->second.first->write(*EncodeFrame(
                EFrameKind::Rpc,
                QJsonDocument(answer).toJson(QJsonDocument::Compact)));
            Waiting_.erase(it);
        };
    }
    bool Listen(const QString& path) { return Server_.listen(path); }
    int Commands() const { return Commands_; }

private:
    void OnReadyRead(QLocalSocket* socket) {
        FrameDecoder& decoder = Decoders_[socket];
        decoder.Feed(socket->readAll());
        while (const auto frame = decoder.Next()) {
            const QJsonObject request =
                QJsonDocument::fromJson(frame->Body).object();
            const QJsonValue id = request.value("id");
            if (request.value("method").toString() == "hello") {
                const QJsonObject result{
                    {"protocol", protocol::VERSION},
                    {"ghosttyVt", QString::fromStdString(GhosttyVtVersion())},
                    {"roostd", QString::fromStdString(VersionString())}};
                socket->write(
                    *EncodeFrame(EFrameKind::Rpc,
                                 QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                                           {"id", id},
                                                           {"result", result}})
                                     .toJson(QJsonDocument::Compact)));
                continue;
            }
            ++Commands_;
            const QJsonObject params = request.value("params").toObject();
            Waiting_[Backend_.Send(params.value("command").toString(),
                                   params.value("args"))] = {socket, id};
        }
    }

    Backend& Backend_;
    QLocalServer Server_;
    std::map<QLocalSocket*, FrameDecoder> Decoders_;
    std::map<qint64, std::pair<QLocalSocket*, QJsonValue>> Waiting_;
    int Commands_ = 0;
};

}  // namespace

class ClaudeDialogTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& relative) const {
        return Dir_->filePath(relative);
    }
    void WriteFile(const QString& path, const QByteArray& content,
                   bool executable = false) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(content);
        file.close();
        if (executable) {
            QVERIFY(QFile::setPermissions(path, QFileDevice::ReadOwner |
                                                    QFileDevice::WriteOwner |
                                                    QFileDevice::ExeOwner));
        }
    }
    void Agents(const QJsonObject& entry) {
        WriteFile(
            Path("agents.json.tmp"),
            QJsonDocument(QJsonArray{entry}).toJson(QJsonDocument::Compact));
        QVERIFY(QFile::remove(Path("agents.json")) ||
                !QFileInfo::exists(Path("agents.json")));
        QVERIFY(QFile::rename(Path("agents.json.tmp"), Path("agents.json")));
    }
    QString Calls() const {
        QFile log(Path("calls.log"));
        return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll())
                                             : QString();
    }

    // The helper, started with the request on its stdin.
    std::unique_ptr<QProcess> StartHelper(const QString& socket,
                                          const QJsonObject& request) {
        auto helper = std::make_unique<QProcess>();
        QProcessEnvironment environment;
        environment.insert("ROOST_SOCKET", socket);
        environment.insert("HOME", Path("home"));
        helper->setProcessEnvironment(environment);
        helper->setProcessChannelMode(QProcess::ForwardedErrorChannel);
        helper->start(DIALOG_HOOK_PATH, {});
        helper->write(QJsonDocument(request).toJson(QJsonDocument::Compact));
        helper->closeWriteChannel();
        return helper;
    }

    // The helper waits on a dialog of the open chat; the card is in the feed.
    std::unique_ptr<QProcess> OpenDialog(const QJsonObject& request) {
        auto helper = StartHelper(Path("roostd.sock"), request);
        if (!QTest::qWaitFor([&] { return !Backend_.Dialog().isEmpty(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        return helper;
    }

    // The person answers on the card; what the helper printed.
    QJsonObject Answer(QProcess& helper, const QJsonObject& answer) {
        const QJsonObject reply =
            Backend_.Run("claude.chat.answer",
                         QJsonObject{{"session", "s1"},
                                     {"dialog", Backend_.Dialog().value("id")},
                                     {"answer", answer}});
        if (reply.contains("error") || reply.contains("timeout")) {
            return {{"error", reply}};
        }
        return Finished(helper)
                   ? QJsonDocument::fromJson(helper.readAllStandardOutput())
                         .object()
                   : QJsonObject{{"timeout", true}};
    }
    // Waits with the event loop running: this test is the roostd that the
    // helper waits on.
    static bool Finished(QProcess& process) {
        return QTest::qWaitFor(
            [&] { return process.state() == QProcess::NotRunning; },
            TIMEOUT_MS);
    }
    static QJsonObject Decision(const QJsonObject& output) {
        return output.value("hookSpecificOutput")
            .toObject()
            .value("decision")
            .toObject();
    }

    bool StartBackend() {
        return Backend_.Start(Dir_->path(), {"--dialog-hook", DIALOG_HOOK_PATH,
                                             "--marketplace", MARKETPLACE_DIR});
    }
    // The chat of s1 is open, and the session waits in a dialog.
    bool OpenChat() {
        if (!StartBackend()) {
            return false;
        }
        const QJsonObject opened =
            Backend_.Run("claude.chat.open", QJsonObject{{"session", "s1"}});
        return opened.contains("result");
    }

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        Backend_.Events.clear();
        Backend_.OnResponse = nullptr;
        Roostd_ = std::make_unique<FakeRoostd>(Backend_);
        QVERIFY(Roostd_->Listen(Path("roostd.sock")));
        const QString versionDirectory = Path("data/claude-acp/" + VERSION);
        QVERIFY(QDir().mkpath(versionDirectory));
        QVERIFY(
            QFile::copy(FAKE_ACP_PATH, versionDirectory + "/claude-agent-acp"));
        QVERIFY(QFile::setPermissions(versionDirectory + "/claude-agent-acp",
                                      QFileDevice::ReadOwner |
                                          QFileDevice::WriteOwner |
                                          QFileDevice::ExeOwner));
        WriteFile(
            versionDirectory + "/installed.json",
            QJsonDocument(QJsonObject{{"version", VERSION},
                                      {"sha256", QString::fromLatin1(SHA)}})
                .toJson());
        WriteFile(
            Path("pin.json"),
            QJsonDocument(
                QJsonObject{
                    {"version", VERSION},
                    {"archives",
                     QJsonObject{
                         {roost::claude::ChatRuntime::PlatformName(),
                          QJsonObject{{"url", "http://127.0.0.1:1/a"},
                                      {"sha256", QString::fromLatin1(SHA)},
                                      {"cmd", "./claude-agent-acp"},
                                      {"bytes", 1}}}}}})
                .toJson());
        WriteFile(
            Path("config/fake-acp/" + SID1 + ".json"),
            QJsonDocument(
                QJsonObject{{"steps", QJsonArray{QJsonObject{
                                          {"file", "plain_turn.updates.ndjson"},
                                          {"group", 0}}}}})
                .toJson(QJsonDocument::Compact));
        WriteFile(Path("config/projects/-work-p1/" + SID1 + ".jsonl"), "{}\n");
        // A fake `claude`: logs its arguments, prints agents.json for
        // `agents`; `plugin list --json` tells whether plugin.installed is
        // there, install and uninstall make and remove it.
        WriteFile(
            Path("home/bin/claude"),
            QStringLiteral(
                "#!/bin/sh\n"
                "echo \"$@\" >> \"%1/calls.log\"\n"
                "case \"$1 $2\" in\n"
                "\"agents --json\") cat \"%1/agents.json\" ;;\n"
                "\"plugin list\") if [ -f \"%1/plugin.installed\" ]; then "
                "echo '[{\"id\":\"roost@roost\",\"enabled\":true}]'; "
                "else echo '[]'; fi ;;\n"
                "\"plugin install\") touch \"%1/plugin.installed\" ;;\n"
                "\"plugin uninstall\") rm -f \"%1/plugin.installed\" ;;\n"
                "esac\n")
                .arg(Dir_->path())
                .toUtf8(),
            true);
        Agents(Entry("blocked", "permission prompt"));
    }

    void cleanup() {
        Backend_.Stop();
        Backend_.Events.clear();
        Roostd_.reset();
    }

    // The permission card carries the command; Allow, Allow always and Deny
    // return what the person chose, and nothing else.
    void AllowReturnsAllowAndNoUpdate() {
        QVERIFY(OpenChat());
        const auto helper = OpenDialog(
            Request("Bash", {{"command", "npm test"}, {"description", "Run"}},
                    SUGGESTIONS));
        QVERIFY(helper);
        const QJsonObject card = Backend_.Dialog();
        QCOMPARE(card.value("kind").toString(), QString("permission"));
        QCOMPARE(card.value("summary").toString(), QString("npm test"));
        QCOMPARE(card.value("suggestions").toArray(),
                 QJsonArray{"Bash(npm test:*)"});
        const QJsonObject output = Answer(*helper, {{"choice", "allow"}});
        QCOMPARE(
            output,
            (QJsonObject{{"hookSpecificOutput",
                          QJsonObject{{"hookEventName", "PermissionRequest"},
                                      {"decision",
                                       QJsonObject{{"behavior", "allow"}}}}}}));
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
    }

    void AllowAlwaysCarriesTheSuggestionsOfTheRequest() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}, SUGGESTIONS));
        QVERIFY(helper);
        const QJsonObject decision =
            Decision(Answer(*helper, {{"choice", "allowAlways"}}));
        QCOMPARE(decision.value("behavior").toString(), QString("allow"));
        QCOMPARE(decision.value("updatedPermissions").toArray(), SUGGESTIONS);
    }

    // A request with no suggestion has no Allow always: the answer is refused
    // and the card stays for another choice.
    void AllowAlwaysWithNoSuggestionIsRefused() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}));
        QVERIFY(helper);
        const QJsonObject reply = Backend_.Run(
            "claude.chat.answer",
            QJsonObject{{"session", "s1"},
                        {"dialog", Backend_.Dialog().value("id")},
                        {"answer", QJsonObject{{"choice", "allowAlways"}}}});
        QVERIFY(reply.contains("error"));
        QVERIFY(!Backend_.Dialog().isEmpty());
        const QJsonObject decision =
            Decision(Answer(*helper, {{"choice", "allow"}}));
        QCOMPARE(decision.value("behavior").toString(), QString("allow"));
    }

    void DenyCarriesTheMessage() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "rm -rf x"}}));
        QVERIFY(helper);
        const QJsonObject decision = Decision(
            Answer(*helper, {{"choice", "deny"}, {"message", "not that"}}));
        QCOMPARE(decision,
                 (QJsonObject{{"behavior", "deny"}, {"message", "not that"}}));
    }

    void AnEditShowsItsDiff() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Edit", {{"file_path", "/work/p1/a.txt"},
                                        {"old_string", "one"},
                                        {"new_string", "two"}}));
        QVERIFY(helper);
        const QJsonArray diffs = Backend_.Dialog().value("diffs").toArray();
        QCOMPARE(diffs.size(), 1);
        QCOMPARE(diffs.at(0).toObject().value("oldText").toString(),
                 QString("one"));
        QCOMPARE(diffs.at(0).toObject().value("newText").toString(),
                 QString("two"));
        Answer(*helper, {{"choice", "deny"}});
    }

    void AQuestionReturnsItsAnswers() {
        QVERIFY(OpenChat());
        const QJsonObject input{
            {"questions",
             QJsonArray{QJsonObject{
                 {"question", "Which color?"},
                 {"header", "Color"},
                 {"multiSelect", false},
                 {"options", QJsonArray{QJsonObject{{"label", "red"},
                                                    {"description", "R"}},
                                        QJsonObject{{"label", "blue"},
                                                    {"description", "B"}}}}}}}};
        const auto helper = OpenDialog(Request("AskUserQuestion", input));
        QVERIFY(helper);
        QCOMPARE(Backend_.Dialog().value("kind").toString(),
                 QString("question"));
        QCOMPARE(Backend_.Dialog().value("questions").toArray().size(), 1);
        const QJsonObject decision = Decision(Answer(
            *helper, {{"choice", "submit"},
                      {"answers", QJsonObject{{"Which color?", "blue"}}}}));
        QCOMPARE(decision.value("behavior").toString(), QString("allow"));
        const QJsonObject updated = decision.value("updatedInput").toObject();
        QCOMPARE(updated.value("answers").toObject(),
                 (QJsonObject{{"Which color?", "blue"}}));
        QCOMPARE(updated.value("questions"), input.value("questions"));
    }

    // An answer to a question that was not asked is no decision.
    void AnAnswerToAnotherQuestionIsRefused() {
        QVERIFY(OpenChat());
        const auto helper = OpenDialog(Request(
            "AskUserQuestion",
            {{"questions", QJsonArray{QJsonObject{{"question", "Which?"}}}}}));
        QVERIFY(helper);
        const QJsonObject reply = Backend_.Run(
            "claude.chat.answer",
            QJsonObject{
                {"session", "s1"},
                {"dialog", Backend_.Dialog().value("id")},
                {"answer",
                 QJsonObject{{"choice", "submit"},
                             {"answers", QJsonObject{{"Else?", "x"}}}}}});
        QVERIFY(reply.contains("error"));
        Answer(*helper, {{"choice", "submit"}, {"answers", QJsonObject{}}});
    }

    void APlanIsApprovedOrKeptPlanning() {
        QVERIFY(OpenChat());
        const QJsonObject input{{"plan", "1. Do it"}};
        {
            const auto helper = OpenDialog(Request("ExitPlanMode", input));
            QVERIFY(helper);
            QCOMPARE(Backend_.Dialog().value("plan").toString(),
                     QString("1. Do it"));
            const QJsonObject decision =
                Decision(Answer(*helper, {{"choice", "approve"}}));
            QCOMPARE(decision, (QJsonObject{{"behavior", "allow"},
                                            {"updatedInput", input}}));
        }
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
        const auto helper = OpenDialog(Request("ExitPlanMode", input));
        QVERIFY(helper);
        const QJsonObject decision = Decision(Answer(
            *helper, {{"choice", "keepPlanning"}, {"message", "more tests"}}));
        QCOMPARE(decision, (QJsonObject{{"behavior", "deny"},
                                        {"message", "more tests"}}));
    }

    // The dialog is answered in the terminal: the listing no longer waits.
    // The card goes and the helper ends with no output.
    void AnAnswerInTheTerminalEndsTheHelperWithNoDecision() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}, SUGGESTIONS));
        QVERIFY(helper);
        Agents(Entry("working"));
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
    }

    // A chat that closes ends the waiting helper too.
    void ClosingTheChatEndsTheHelperWithNoDecision() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}));
        QVERIFY(helper);
        QVERIFY(
            Backend_.Run("claude.chat.close", QJsonObject{{"session", "s1"}})
                .contains("result"));
        QVERIFY(Finished(*helper));
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    // A request of a session with no open chat is no one's: no output, at once.
    void ARequestOfAnotherSessionGetsNoOutput() {
        QVERIFY(OpenChat());
        QJsonObject request = Request("Bash", {{"command", "ls"}});
        request.insert("session_id", "22222222-2222-4222-8222-222222222222");
        const auto helper = StartHelper(Path("roostd.sock"), request);
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QVERIFY(Backend_.Dialog().isEmpty());
    }

    // No roostd at the socket: exit 0 with no output, nothing waits.
    void NoRoostdIsNoOutput() {
        const auto helper = StartHelper(Path("nobody.sock"),
                                        Request("Bash", {{"command", "ls"}}));
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitStatus(), QProcess::NormalExit);
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    void GarbageOnStdinIsNoOutput() {
        auto helper = std::make_unique<QProcess>();
        helper->start(DIALOG_HOOK_PATH, {});
        helper->write("not json");
        helper->closeWriteChannel();
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    // Install adds the marketplace and the plugin, with the path of the helper
    // in the copy it installs from; Remove takes both away; the state is what
    // `claude plugin list` says.
    void InstallAndRemoveGoThroughClaudePlugin() {
        QVERIFY(StartBackend());
        const auto state = [&](const QString& action) {
            return Backend_
                .Run("claude.chat.dialogPlugin",
                     QJsonObject{{"action", action}})
                .value("result")
                .toObject()
                .value("state")
                .toString();
        };
        QCOMPARE(state("status"), QString("absent"));
        QVERIFY(!Calls().contains("plugin marketplace add"));
        QCOMPARE(state("install"), QString("installed"));
        const QString calls = Calls();
        QVERIFY(calls.contains("plugin marketplace add " +
                               Path("data/claude-plugin")));
        QVERIFY(calls.contains("plugin install roost@roost"));
        QFile hooks(Path("data/claude-plugin/roost/hooks/hooks.json"));
        QVERIFY(hooks.open(QIODevice::ReadOnly));
        const QJsonObject hook = QJsonDocument::fromJson(hooks.readAll())
                                     .object()
                                     .value("hooks")
                                     .toObject()
                                     .value("PermissionRequest")
                                     .toArray()
                                     .at(0)
                                     .toObject()
                                     .value("hooks")
                                     .toArray()
                                     .at(0)
                                     .toObject();
        QCOMPARE(hook.value("command").toString(),
                 QString("\"%1\"").arg(DIALOG_HOOK_PATH));
        QCOMPARE(state("status"), QString("installed"));
        QCOMPARE(state("remove"), QString("absent"));
        QVERIFY(Calls().contains("plugin uninstall roost@roost"));
        QVERIFY(Calls().contains("plugin marketplace remove roost"));
        QVERIFY(Backend_
                    .Run("claude.chat.dialogPlugin",
                         QJsonObject{{"action", "bogus"}})
                    .contains("error"));
    }

    // Nothing installs on its own: opening a chat and a dialog never run
    // `claude plugin install`.
    void NothingInstallsByItself() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}));
        QVERIFY(helper);
        Answer(*helper, {{"choice", "allow"}});
        QVERIFY(!Calls().contains("plugin install"));
        QVERIFY(!Calls().contains("marketplace add"));
    }

private:
    std::unique_ptr<QTemporaryDir> Dir_;
    Backend Backend_;
    std::unique_ptr<FakeRoostd> Roostd_;
};

QTEST_MAIN(ClaudeDialogTest)
#include "claude_dialog_test.moc"
