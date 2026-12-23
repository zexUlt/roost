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
#include <QUuid>

#include <functional>
#include <map>
#include <memory>
#include <optional>

#include "claude/backend/chat_dialogs.hpp"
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

    bool Start(const QString& root, const QStringList& flags,
               const QProcessEnvironment& extra = {}) {
        QProcessEnvironment environment = extra;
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
    // The params of every commands.run that the helper sent.
    QList<QJsonObject> Params;
    // What a stranger on the socket would answer to the first commands.run,
    // instead of the adapter.
    std::optional<QJsonObject> Forged;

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
            Params.append(request.value("params").toObject());
            if (Forged) {
                socket->write(
                    *EncodeFrame(EFrameKind::Rpc,
                                 QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                                           {"id", id},
                                                           {"result", *Forged}})
                                     .toJson(QJsonDocument::Compact)));
                continue;
            }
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

    // The helper for a request of a chat that is not open: the backend has
    // taken it (it is held there), and the helper waits.
    std::unique_ptr<QProcess> HeldHelper(const QJsonObject& request) {
        const int before = Roostd_->Commands();
        auto helper = StartHelper(Path("roostd.sock"), request);
        if (!QTest::qWaitFor([&] { return Roostd_->Commands() > before; },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        return helper;
    }
    // Opens the chat of s1 once the listing has it; the card of its status.
    QJsonObject OpenedDialog() {
        QJsonObject opened;
        (void)QTest::qWaitFor(
            [&] {
                opened = Backend_.Run("claude.chat.open",
                                      QJsonObject{{"session", "s1"}});
                return opened.contains("result");
            },
            TIMEOUT_MS);
        return opened.value("result")
            .toObject()
            .value("status")
            .toObject()
            .value("dialog")
            .toObject();
    }
    // `claude agents` ran `count` more times: at least one run began after
    // now and was applied.
    bool WaitForListings(int count) {
        const auto runs = [this] { return Calls().count("agents --json"); };
        const qsizetype before = runs();
        return QTest::qWaitFor([&] { return runs() >= before + count; },
                               TIMEOUT_MS);
    }

    // A listing run that has read the file waits for the gate to go: its
    // answer is older than whatever the test does meanwhile. Polls do not
    // overlap, so what is applied after the release is that run, then the
    // ones that start later. `blocked` tells that a run is waiting.
    bool HoldAListing() {
        WriteFile(Path("gate"), "");
        return QTest::qWaitFor([&] { return QFile::exists(Path("blocked")); },
                               TIMEOUT_MS);
    }
    void ReleaseListings() { QVERIFY(QFile::remove(Path("gate"))); }
    // The adapter has handled what the test sent before: its commands come in
    // order on one pipe.
    bool AdapterCaughtUp() {
        return Backend_
            .Run("claude.chat.dialogPlugin", QJsonObject{{"action", "status"}})
            .contains("result");
    }
    bool ChatIsRemoved() const {
        for (const BusEvent& event : Backend_.Events) {
            if (event.Name == "claude.chat.s1.status" &&
                event.Payload.value("state").toString() == "removed") {
                return true;
            }
        }
        return false;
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
                "\"agents --json\") out=$(cat \"%1/agents.json\"); "
                "while [ -f \"%1/gate\" ]; do touch \"%1/blocked\"; sleep "
                "0.05; done; "
                "printf '%s\\n' \"$out\" ;;\n"
                "\"plugin list\") if [ -f \"%1/plugin.installed\" ]; then "
                "echo '[{\"id\":\"roost@roost\",\"enabled\":true}]'; "
                "else echo '[]'; fi ;;\n"
                "\"plugin install\") touch \"%1/plugin.installed\" ;;\n"
                "\"plugin uninstall\") if [ -f \"%1/uninstall.fails\" ]; then "
                "echo boom >&2; exit 1; fi; "
                "rm -f \"%1/plugin.installed\" ;;\n"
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
                 QJsonArray{"allow Bash(npm test:*) in localSettings"});
        // A random id, not a counter that a restart of the adapter repeats.
        QVERIFY(!QUuid::fromString(card.value("id").toString()).isNull());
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

    void AnEditOfEveryOccurrenceSaysSo() {
        QVERIFY(OpenChat());
        const QJsonObject every{{"old_string", "one"},
                                {"new_string", "two"},
                                {"replace_all", true}};
        const QJsonObject once{{"old_string", "one"}, {"new_string", "two"}};
        const auto with = [](QJsonObject input) {
            input.insert("file_path", "/work/p1/a.txt");
            return input;
        };
        const QList<QPair<QJsonObject, bool>> cases{
            {Request("Edit", with(every)), true},
            {Request("Edit", with(once)), false},
            {Request("MultiEdit", with({{"edits", QJsonArray{once, every}}})),
             true}};
        for (const auto& [request, replaceAll] : cases) {
            const auto helper = OpenDialog(request);
            QVERIFY(helper);
            QCOMPARE(Backend_.Dialog().value("replaceAll").toBool(),
                     replaceAll);
            Answer(*helper, {{"choice", "deny"}});
            QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
        }
    }

    // The diff of a Write is all additions, so the card says when a file goes.
    void AWriteSaysWhenItReplacesAFile() {
        QVERIFY(OpenChat());
        QFile there(Path("there.txt"));
        QVERIFY(there.open(QIODevice::WriteOnly));
        there.close();
        QVERIFY(QFile::link(Path("there.txt"), Path("link.txt")));
        // {path, replacesFile, mayReplaceFile}
        QList<std::tuple<QString, bool, bool>> cases{
            {Path("there.txt"), true, false},
            {Path("new.txt"), false, false},
            // Not followed.
            {Path("link.txt"), false, true},
            {"relative.txt", false, true}};
#ifdef Q_OS_DARWIN
        // macOS would ask for access: the backend does not look.
        cases.append({Path("home/Documents/a.txt"), false, true});
#endif
        for (const auto& [path, replaces, may] : cases) {
            const auto helper = OpenDialog(
                Request("Write", {{"file_path", path}, {"content", "x"}}));
            QVERIFY(helper);
            const QJsonObject card = Backend_.Dialog();
            QVERIFY2(card.value("replacesFile").toBool() == replaces &&
                         card.value("mayReplaceFile").toBool() == may,
                     qUtf8Printable(path));
            Answer(*helper, {{"choice", "deny"}});
            QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
        }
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
        Answer(*helper, {{"choice", "submit"},
                         {"answers", QJsonObject{{"Which?", "x"}}}});
    }

    // No answers, or only some of the questions answered, is no decision.
    void AnIncompleteAnswerIsRefused() {
        QVERIFY(OpenChat());
        const auto helper = OpenDialog(Request(
            "AskUserQuestion",
            {{"questions", QJsonArray{QJsonObject{{"question", "A?"}},
                                      QJsonObject{{"question", "B?"}}}}}));
        QVERIFY(helper);
        for (const QJsonObject& answers :
             {QJsonObject{}, QJsonObject{{"A?", "x"}}}) {
            const QJsonObject reply = Backend_.Run(
                "claude.chat.answer",
                QJsonObject{{"session", "s1"},
                            {"dialog", Backend_.Dialog().value("id")},
                            {"answer", QJsonObject{{"choice", "submit"},
                                                   {"answers", answers}}}});
            QVERIFY(reply.contains("error"));
        }
        QVERIFY(!Backend_.Dialog().isEmpty());
        Answer(*helper, {{"choice", "submit"},
                         {"answers", QJsonObject{{"A?", "x"}, {"B?", "y"}}}});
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

    // A chat that closes keeps the dialog: the card goes with the chat and
    // comes back when the chat opens again (the same for a switch to another
    // session and back).
    void ClosingTheChatKeepsTheDialogAndReopeningShowsIt() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "npm test"}}));
        QVERIFY(helper);
        QVERIFY(
            Backend_.Run("claude.chat.close", QJsonObject{{"session", "s1"}})
                .contains("result"));
        QVERIFY(Backend_.Dialog().isEmpty());
        QVERIFY(WaitForListings(2));
        QVERIFY(helper->state() == QProcess::Running);
        const QJsonObject card = OpenedDialog();
        QCOMPARE(card.value("summary").toString(), QString("npm test"));
        QVERIFY(
            Backend_
                .Run("claude.chat.answer",
                     QJsonObject{{"session", "s1"},
                                 {"dialog", card.value("id")},
                                 {"answer", QJsonObject{{"choice", "allow"}}}})
                .contains("result"));
        QVERIFY(Finished(*helper));
        QCOMPARE(
            Decision(QJsonDocument::fromJson(helper->readAllStandardOutput())
                         .object())
                .value("behavior")
                .toString(),
            QString("allow"));
    }

    // The chat that closed stays loaded (warm): its dialog is held, a newer
    // request queues behind it (both helpers wait), and the chat opens with the
    // older card and shows the newer one after it.
    void AWarmChatHoldsANewDialogUntilItOpens() {
        QVERIFY(OpenChat());
        const auto first =
            OpenDialog(Request("Bash", {{"command", "npm test"}}));
        QVERIFY(first);
        QVERIFY(
            Backend_.Run("claude.chat.close", QJsonObject{{"session", "s1"}})
                .contains("result"));
        QVERIFY(WaitForListings(2));
        QVERIFY(first->state() == QProcess::Running);
        const auto second = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(second);
        QVERIFY(Backend_.Dialog().isEmpty());
        QVERIFY(WaitForListings(2));
        QVERIFY(first->state() == QProcess::Running);
        QVERIFY(second->state() == QProcess::Running);
        const QJsonObject card = OpenedDialog();
        QCOMPARE(card.value("summary").toString(), QString("npm test"));
        // The card reaches the feed after the reply of open; Answer reads its
        // id from the feed.
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("npm test"), TIMEOUT_MS);
        QCOMPARE(Decision(Answer(*first, {{"choice", "allow"}}))
                     .value("behavior")
                     .toString(),
                 QString("allow"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("ls"), TIMEOUT_MS);
        QVERIFY(
            Backend_
                .Run("claude.chat.answer",
                     QJsonObject{{"session", "s1"},
                                 {"dialog", Backend_.Dialog().value("id")},
                                 {"answer", QJsonObject{{"choice", "allow"}}}})
                .contains("result"));
        QVERIFY(Finished(*second));
        QCOMPARE(
            Decision(QJsonDocument::fromJson(second->readAllStandardOutput())
                         .object())
                .value("behavior")
                .toString(),
            QString("allow"));
    }

    // A chat that was never opened holds the request the same way, and a
    // newer request of the session queues behind it.
    void ARequestOfANeverOpenedChatAppearsWhenItOpens() {
        QVERIFY(StartBackend());
        const auto older = HeldHelper(Request("Bash", {{"command", "pwd"}}));
        QVERIFY(older);
        const auto helper = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(helper);
        QVERIFY(WaitForListings(2));
        QVERIFY(older->state() == QProcess::Running);
        QVERIFY(helper->state() == QProcess::Running);
        QCOMPARE(OpenedDialog().value("summary").toString(), QString("pwd"));
        QCOMPARE(Decision(Answer(*older, {{"choice", "allow"}}))
                     .value("behavior")
                     .toString(),
                 QString("allow"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("ls"), TIMEOUT_MS);
    }

    // The listing does not show a dialog for the request even after it: the
    // session is not waiting in one (it was answered before the request, or
    // the hook came first). `--all` keeps stopped sessions in the listing, so
    // the session never disappears: the request ends by the listing alone.
    void AHeldRequestOfASessionWithNoDialogEnds() {
        Agents(Entry("working"));
        QVERIFY(StartBackend());
        QVERIFY(WaitForListings(2));
        const auto helper = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(helper);
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QVERIFY(OpenedDialog().isEmpty());
    }

    // A run that began before the request is older news: it does not end a
    // request of a session it does not have. The session shows in the next
    // listing, and the chat opens with the card.
    void AListingOlderThanTheRequestDoesNotEndIt() {
        Agents(Entry("working"));
        QVERIFY(StartBackend());
        QVERIFY(WaitForListings(2));
        QVERIFY(HoldAListing());
        QJsonObject request = Request("Bash", {{"command", "ls"}});
        request.insert("session_id", "22222222-2222-4222-8222-222222222222");
        const auto helper = HeldHelper(request);
        QVERIFY(helper);
        QVERIFY(AdapterCaughtUp());
        QJsonObject entry = Entry("blocked", "permission prompt");
        entry.insert("sessionId", "22222222-2222-4222-8222-222222222222");
        Agents(entry);
        ReleaseListings();
        QVERIFY(WaitForListings(2));
        QVERIFY(helper->state() == QProcess::Running);
        QCOMPARE(OpenedDialog().value("summary").toString(), QString("ls"));
    }

    // The request comes while the open chat has no session in the listing: the
    // chat takes it when the session is back.
    void AnOpenChatTakesARequestThatCameWhileTheSessionWasAway() {
        QVERIFY(OpenChat());
        QJsonObject other = Entry("working");
        other.insert("id", "s2");
        other.insert("sessionId", "22222222-2222-4222-8222-222222222222");
        Agents(other);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIsRemoved(), TIMEOUT_MS);
        QVERIFY(HoldAListing());
        const auto helper = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(helper);
        QVERIFY(AdapterCaughtUp());
        Agents(Entry("blocked", "permission prompt"));
        ReleaseListings();
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("ls"), TIMEOUT_MS);
        const QJsonObject decision =
            Decision(Answer(*helper, {{"choice", "allow"}}));
        QCOMPARE(decision.value("behavior").toString(), QString("allow"));
    }

    // The terminal answered while no chat was open: the listing no longer
    // shows the dialog, and the helper gets no decision.
    void AHeldRequestEndsWhenTheListingNoLongerShowsTheDialog() {
        QVERIFY(StartBackend());
        const auto helper = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(helper);
        QVERIFY(WaitForListings(2));
        QVERIFY(helper->state() == QProcess::Running);
        Agents(Entry("working"));
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    // The session leaves the listing: nothing is left to answer.
    void AHeldRequestEndsWhenTheSessionDisappears() {
        QVERIFY(StartBackend());
        const auto helper = HeldHelper(Request("Bash", {{"command", "ls"}}));
        QVERIFY(helper);
        QVERIFY(WaitForListings(2));
        QVERIFY(helper->state() == QProcess::Running);
        QJsonObject other = Entry("working");
        other.insert("id", "s2");
        other.insert("sessionId", "22222222-2222-4222-8222-222222222222");
        Agents(other);
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    // A request of a session that the listing does not have is no one's: no
    // output once a listing shows that.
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
        QProcessEnvironment environment;
        environment.insert("ROOST_SOCKET", Path("roostd.sock"));
        environment.insert("HOME", Path("home"));
        helper->setProcessEnvironment(environment);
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
                 QString("'%1'").arg(DIALOG_HOOK_PATH));
        // The Stop hook runs the same helper, with a short timeout.
        hooks.seek(0);
        const QJsonObject stop = QJsonDocument::fromJson(hooks.readAll())
                                     .object()
                                     .value("hooks")
                                     .toObject()
                                     .value("Stop")
                                     .toArray()
                                     .at(0)
                                     .toObject()
                                     .value("hooks")
                                     .toArray()
                                     .at(0)
                                     .toObject();
        QCOMPARE(stop.value("command").toString(),
                 QString("'%1'").arg(DIALOG_HOOK_PATH));
        QVERIFY(stop.value("timeout").toInt() > 0 &&
                stop.value("timeout").toInt() <= 10);
        // Its output is not needed: the end of a turn does not wait for it.
        // The permission hook answers, so it is synchronous.
        QVERIFY(stop.value("async").toBool());
        QVERIFY(!hook.contains("async"));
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

    // The hook command in the copy of the plugin that Claude Code installs
    // from.
    QString InstalledCommand() {
        QFile hooks(Path("data/claude-plugin/roost/hooks/hooks.json"));
        if (!hooks.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(hooks.readAll())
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
            .toObject()
            .value("command")
            .toString();
    }
    QString PluginState(const QString& action) {
        return Backend_
            .Run("claude.chat.dialogPlugin", QJsonObject{{"action", action}})
            .value("result")
            .toObject()
            .value("state")
            .toString();
    }

    // The path goes through a shell: `$`, a backtick and a space in it are
    // part of the name, nothing is expanded or run.
    void TheHookPathWithShellCharactersRunsAsItIs() {
        const QString hook = Path("we ird $HOME `touch pwned`/hook");
        WriteFile(hook, "#!/bin/sh\necho ran\n", true);
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR}));
        QCOMPARE(PluginState("install"), QString("installed"));
        const QString command = InstalledCommand();
        QCOMPARE(command, QString("'%1'").arg(hook));
        QProcess shell;
        shell.setWorkingDirectory(Dir_->path());
        shell.start("/bin/sh", {"-c", command});
        QVERIFY(Finished(shell));
        QCOMPARE(shell.readAllStandardOutput().trimmed(), QByteArray("ran"));
        QVERIFY(!QFileInfo::exists(Path("pwned")));
    }

    // In an AppImage the mount of the helper changes on every run: the command
    // is the AppImage itself with the flag that runs the helper.
    void InAnAppImageTheHookCommandIsTheAppImageWithAFlag() {
        const QString appImage = Path("apps/roost.AppImage");
        WriteFile(appImage, "#!/bin/sh\n", true);
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", "/tmp/.mount_gone/usr/bin/hook", "--appimage",
             appImage, "--marketplace", MARKETPLACE_DIR}));
        QCOMPARE(PluginState("install"), QString("installed"));
        QCOMPARE(InstalledCommand(),
                 QString("'%1' '--claude-hook'").arg(appImage));
    }

    // Installed, but the helper that the command runs is gone: not
    // "installed".
    void AMissingHelperIsNotInstalled() {
        const QString hook = Path("bin/hook");
        WriteFile(hook, "#!/bin/sh\n", true);
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR}));
        QCOMPARE(PluginState("install"), QString("installed"));
        QCOMPARE(PluginState("status"), QString("installed"));
        QVERIFY(QFile::remove(hook));
        QCOMPARE(PluginState("status"), QString("stale"));
        // A reinstall takes the old plugin away first.
        QVERIFY(QFile::copy(DIALOG_HOOK_PATH, hook));
        QCOMPARE(PluginState("install"), QString("installed"));
        QVERIFY(Calls().contains("plugin uninstall roost@roost"));
        QCOMPARE(PluginState("status"), QString("installed"));
    }

    // The copy that Claude Code reads is written only by Install: one from an
    // older roost has no Stop hook, and reads back "stale" (the reinstall
    // writes it), while a current one is "installed".
    void ACopyWithoutTheStopHookIsStaleUntilReinstalled() {
        QVERIFY(StartBackend());
        QCOMPARE(PluginState("install"), QString("installed"));
        QCOMPARE(PluginState("status"), QString("installed"));
        const QString path = Path("data/claude-plugin/roost/hooks/hooks.json");
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QJsonObject hooks = document.value("hooks").toObject();
        hooks.remove("Stop");
        document.insert("hooks", hooks);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(document).toJson());
        file.close();
        QCOMPARE(PluginState("status"), QString("stale"));
        QCOMPARE(PluginState("install"), QString("installed"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(QJsonDocument::fromJson(file.readAll())
                    .object()
                    .value("hooks")
                    .toObject()
                    .contains("Stop"));
        QCOMPARE(PluginState("status"), QString("installed"));
    }

    // The whole copy is compared, not only hooks.json: an install of an older
    // roost has no skill, and roost-show must stay a program.
    void ACopyThatDiffersIsStaleUntilReinstalled() {
        QVERIFY(StartBackend());
        QCOMPARE(PluginState("install"), QString("installed"));
        const QString plugin = Path("data/claude-plugin/roost/");
        const QString script = plugin + "bin/roost-show";
        QVERIFY(QFileInfo(script).isExecutable());
        // Not ours.
        WriteFile(plugin + ".DS_Store", "x");
        QCOMPARE(PluginState("status"), QString("installed"));
        const auto reinstalled = [this] {
            QCOMPARE(PluginState("status"), QString("stale"));
            QCOMPARE(PluginState("install"), QString("installed"));
            QCOMPARE(PluginState("status"), QString("installed"));
        };
        QVERIFY(QFile::remove(plugin + "skills/show/SKILL.md"));
        reinstalled();
        QVERIFY(QFile::setPermissions(
            script, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        reinstalled();
        QVERIFY(QFileInfo(script).isExecutable());
        WriteFile(plugin + "skills/gone/SKILL.md", "x");
        reinstalled();
    }

    // Claude Code and the Finder write their own files into the copy, and the
    // Finder into the package too.
    void TheFilesOfOthersDoNotMakeTheCopyStale() {
        const QStringList command{"/usr/bin/true"};
        const QString source = Path("package");
        const QString copy = Path("copy");
        QVERIFY(claude::PrepareMarketplace(MARKETPLACE_DIR, command, source));
        QVERIFY(claude::PrepareMarketplace(source, command, copy));
        WriteFile(source + "/roost/.DS_Store", "x");
        WriteFile(copy + "/roost/.in_use/123", "x");
        WriteFile(copy + "/.git/objects/ab", "x");
        WriteFile(copy + "/roost/Icon\r", "x");
        QVERIFY(claude::CopyIsCurrent(source, command, copy));
        // The hidden files of the plugin are compared.
        WriteFile(copy + "/roost/.claude-plugin/plugin.json", "{}");
        QVERIFY(!claude::CopyIsCurrent(source, command, copy));
    }

    // A reinstall whose uninstall fails reports it and leaves the copy that
    // Claude Code still reads as it was.
    void AFailedUninstallStopsTheReinstall() {
        const QString hook = Path("bin/hook");
        WriteFile(hook, "#!/bin/sh\n", true);
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR}));
        QCOMPARE(PluginState("install"), QString("installed"));
        const QString before = InstalledCommand();
        const QString other = Path("bin/other-hook");
        WriteFile(other, "#!/bin/sh\n", true);
        QVERIFY(QFile::remove(hook));
        WriteFile(Path("uninstall.fails"), "");
        Backend_.Stop();
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", other, "--marketplace", MARKETPLACE_DIR}));
        // The state read back, with the problem; not "installed".
        const QJsonObject reply = Backend_
                                      .Run("claude.chat.dialogPlugin",
                                           QJsonObject{{"action", "install"}})
                                      .value("result")
                                      .toObject();
        QCOMPARE(reply.value("state").toString(), QString("stale"));
        QVERIFY(reply.value("problem").toString().contains("boom"));
        QCOMPARE(InstalledCommand(), before);
        QCOMPARE(Calls().count("plugin install roost@roost"), 1);
    }

    // The command of the relay of the status line (ADR 017) over the real
    // adapter: the settings and the data directory are the temporary ones.
    void TheLimitsRelayCommandTurnsOnAndOff() {
        QVERIFY(StartBackend());
        WriteFile(Path("config/settings.json"),
                  "{\n  \"statusLine\": {\"type\": \"command\", "
                  "\"command\": \"echo mine\"}\n}\n");
        const auto call = [&](const QString& action) {
            return Backend_.Run("claude.chat.limitsRelay",
                                QJsonObject{{"action", action}});
        };
        const auto result = [&](const QString& action) {
            return call(action).value("result").toObject();
        };
        QCOMPARE(result("status"),
                 (QJsonObject{{"state", "off"}, {"hasCommand", true}}));
        QCOMPARE(result("install"),
                 (QJsonObject{{"state", "on"}, {"hasCommand", true}}));
        QVERIFY(QFileInfo(Path("data/claude-limits")).isDir());
        QCOMPARE(result("status"),
                 (QJsonObject{{"state", "on"}, {"hasCommand", true}}));
        QCOMPARE(result("remove"),
                 (QJsonObject{{"state", "off"}, {"hasCommand", true}}));
        QFile settings(Path("config/settings.json"));
        QVERIFY(settings.open(QIODevice::ReadOnly));
        QVERIFY(settings.readAll().contains("\"echo mine\""));
        const QJsonObject unknown = call("explode");
        QVERIFY(unknown.contains("error"));
        QVERIFY(!unknown.contains("result"));
    }

    // The reasons of a refusal that the window acts on are in `error.data`,
    // not in the words: a file that is not JSON, and one that is not.
    void TheLimitsRelayNamesABrokenFileInTheDataOfTheError() {
        QVERIFY(StartBackend());
        WriteFile(Path("config/settings.json"), "{\n  \"model\": ");
        const QJsonObject broken = Backend_
                                       .Run("claude.chat.limitsRelay",
                                            QJsonObject{{"action", "status"}})
                                       .value("error")
                                       .toObject();
        QCOMPARE(broken.value("data").toObject(),
                 (QJsonObject{{"reason", "invalidJson"}}));
        QVERIFY(broken.value("message").toString().contains("not valid JSON"));
        WriteFile(Path("config/settings.json"),
                  "{\"statusLine\": {\"type\": \"static\"}}");
        const QJsonObject refused = Backend_
                                        .Run("claude.chat.limitsRelay",
                                             QJsonObject{{"action", "status"}})
                                        .value("error")
                                        .toObject();
        QVERIFY(!refused.value("data").toObject().contains("reason"));
        QVERIFY(refused.value("message").toString().contains(
            "is not a command; change it by hand or remove it, then Check "
            "Again"));
    }

    // A path with a newline in it is still a JSON string that a strict parser
    // reads back whole.
    void AHookPathWithANewlineWritesValidJson() {
        const QString hook = Path("we\nird/hook");
        WriteFile(hook, "#!/bin/sh\n", true);
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR}));
        QCOMPARE(PluginState("install"), QString("installed"));
        QFile file(Path("data/claude-plugin/roost/hooks/hooks.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray content = file.readAll();
        // Qt's parser lets a raw control character through; JSON does not.
        QVERIFY(!content.contains("we\nird"));
        QJsonParseError error;
        QJsonDocument::fromJson(content, &error);
        QCOMPARE(error.error, QJsonParseError::NoError);
        QCOMPARE(InstalledCommand(), QString("'%1'").arg(hook));
    }

    // $APPIMAGE counts only for a backend that runs inside $APPDIR.
    void AnAppImageOfAnotherEnvironmentIsNotTheHookCommand() {
        const QString appImage = Path("apps/roost.AppImage");
        WriteFile(appImage, "#!/bin/sh\n", true);
        const QString hook = Path("bin/hook");
        WriteFile(hook, "#!/bin/sh\n", true);
        QProcessEnvironment foreign;
        foreign.insert("APPIMAGE", appImage);
        foreign.insert("APPDIR", Path("not-this-mount"));
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR},
            foreign));
        QCOMPARE(PluginState("install"), QString("installed"));
        QCOMPARE(InstalledCommand(), QString("'%1'").arg(hook));
        Backend_.Stop();

        QProcessEnvironment own;
        own.insert("APPIMAGE", appImage);
        own.insert("APPDIR", QFileInfo(CLAUDE_ADAPTER_PATH).canonicalPath());
        QVERIFY(Backend_.Start(
            Dir_->path(),
            {"--dialog-hook", hook, "--marketplace", MARKETPLACE_DIR}, own));
        QCOMPARE(PluginState("install"), QString("installed"));
        QCOMPARE(InstalledCommand(),
                 QString("'%1' '--claude-hook'").arg(appImage));
    }

    // A request over the limit gets no card, so no decision: Claude asks in
    // its terminal. One that fits is shown whole.
    void ACommandOverTheLimitGetsNoCard() {
        QVERIFY(OpenChat());
        const QString whole(20000, 'x');
        const auto shown = OpenDialog(Request("Bash", {{"command", whole}}));
        QVERIFY(shown);
        QCOMPARE(Backend_.Dialog().value("summary").toString(), whole);
        Answer(*shown, {{"choice", "deny"}});
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);

        const auto helper =
            StartHelper(Path("roostd.sock"),
                        Request("Bash", {{"command", QString(20001, 'x')}}));
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QVERIFY(Backend_.Dialog().isEmpty());
    }

    // Every field fits, the card as a whole does not: no card either.
    void AMultiEditOverTheTotalGetsNoCard() {
        QVERIFY(OpenChat());
        const auto edits = [](int count) {
            QJsonArray list;
            for (int i = 0; i < count; ++i) {
                list.append(QJsonObject{{"old_string", QString(10000, 'a')},
                                        {"new_string", QString(10000, 'b')}});
            }
            return list;
        };
        const auto shown =
            OpenDialog(Request("MultiEdit", {{"file_path", "/work/p1/a.txt"},
                                             {"edits", edits(2)}}));
        QVERIFY(shown);
        Answer(*shown, {{"choice", "deny"}});
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);

        const auto helper = StartHelper(
            Path("roostd.sock"),
            Request("MultiEdit",
                    {{"file_path", "/work/p1/a.txt"}, {"edits", edits(5)}}));
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QVERIFY(Backend_.Dialog().isEmpty());
    }

    void ABashCardShowsTheFlagsThatMatter() {
        QVERIFY(OpenChat());
        const auto helper =
            OpenDialog(Request("Bash", {{"command", "ls"},
                                        {"dangerouslyDisableSandbox", true},
                                        {"run_in_background", true}}));
        QVERIFY(helper);
        QCOMPARE(Backend_.Dialog().value("noSandbox").toBool(), true);
        QCOMPARE(Backend_.Dialog().value("inBackground").toBool(), true);
        Answer(*helper, {{"choice", "deny"}});
        const auto plain = OpenDialog(Request("Bash", {{"command", "ls"}}));
        QVERIFY(plain);
        QVERIFY(!Backend_.Dialog().contains("noSandbox"));
        Answer(*plain, {{"choice", "deny"}});
    }

    // Two requests of one session at once (parallel subagents): the second
    // waits behind the first, which keeps its card and gets its answer; the
    // second card comes after, and it is answered too. Neither gets `null`.
    void ConcurrentRequestsOfASessionAreShownInTurn() {
        QVERIFY(OpenChat());
        const auto first = OpenDialog(Request("Bash", {{"command", "first"}}));
        QVERIFY(first);
        const QString firstId = Backend_.Dialog().value("id").toString();
        const int before = Roostd_->Commands();
        const auto second = StartHelper(
            Path("roostd.sock"), Request("Bash", {{"command", "second"}}));
        QTRY_VERIFY_WITH_TIMEOUT(Roostd_->Commands() > before, TIMEOUT_MS);
        QVERIFY(AdapterCaughtUp());
        QCOMPARE(Backend_.Dialog().value("id").toString(), firstId);
        QCOMPARE(first->state(), QProcess::Running);
        QCOMPARE(second->state(), QProcess::Running);
        QCOMPARE(Decision(Answer(*first, {{"choice", "allow"}}))
                     .value("behavior")
                     .toString(),
                 QString("allow"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("second"), TIMEOUT_MS);
        QVERIFY(Backend_.Dialog().value("id").toString() != firstId);
        QCOMPARE(Decision(Answer(*second, {{"choice", "deny"}}))
                     .value("behavior")
                     .toString(),
                 QString("deny"));
    }

    // The last applied listing shows the answered dialog open; a run that
    // read the file before the next request arrived says "working" and is
    // applied after it. That run is older than the request and takes nothing
    // off: the request is not "closed in the terminal".
    void NextRequestSurvivesAListingOlderThanIt() {
        Agents(Entry("blocked", "permission prompt"));
        QVERIFY(OpenChat());
        QVERIFY(WaitForListings(2));
        Agents(Entry("working"));
        QVERIFY(HoldAListing());
        const int before = Roostd_->Commands();
        const auto next = StartHelper(Path("roostd.sock"),
                                      Request("Bash", {{"command", "B"}}));
        QTRY_VERIFY_WITH_TIMEOUT(Roostd_->Commands() > before, TIMEOUT_MS);
        QVERIFY(AdapterCaughtUp());
        Agents(Entry("blocked", "permission prompt"));
        ReleaseListings();
        QVERIFY(WaitForListings(2));
        QCOMPARE(Backend_.Dialog().value("summary").toString(), QString("B"));
        QCOMPARE(next->state(), QProcess::Running);
        QCOMPARE(Decision(Answer(*next, {{"choice", "allow"}}))
                     .value("behavior")
                     .toString(),
                 QString("allow"));
    }

    // Two requests come before a poll, so none was shown open; the terminal
    // shows the second, then the person answers both there. The listings that
    // began after the requests show no dialog: no card is left, and the next
    // request is on the card at once.
    void TwoRequestsAnsweredInTheTerminalLeaveNoCard() {
        Agents(Entry("working"));
        QVERIFY(OpenChat());
        QVERIFY(WaitForListings(2));
        QVERIFY(HoldAListing());
        const int before = Roostd_->Commands();
        const auto first = StartHelper(Path("roostd.sock"),
                                       Request("Bash", {{"command", "A"}}));
        QTRY_VERIFY_WITH_TIMEOUT(Roostd_->Commands() > before, TIMEOUT_MS);
        const auto second = StartHelper(Path("roostd.sock"),
                                        Request("Bash", {{"command", "B"}}));
        QTRY_VERIFY_WITH_TIMEOUT(Roostd_->Commands() > before + 1, TIMEOUT_MS);
        QVERIFY(AdapterCaughtUp());
        Agents(Entry("blocked", "permission prompt"));
        ReleaseListings();
        QVERIFY(WaitForListings(2));
        QCOMPARE(Backend_.Dialog().value("summary").toString(), QString("A"));
        Agents(Entry("working"));
        QVERIFY(Finished(*first));
        QVERIFY(Finished(*second));
        QVERIFY(first->readAllStandardOutput().isEmpty());
        QVERIFY(second->readAllStandardOutput().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
        Agents(Entry("blocked", "permission prompt"));
        const auto third = StartHelper(Path("roostd.sock"),
                                       Request("Bash", {{"command", "C"}}));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("C"), TIMEOUT_MS);
        Answer(*third, {{"choice", "deny"}});
    }

    // The first request was answered in the terminal before any poll showed
    // it; a listing that began after it shows no dialog and takes it off, so
    // the next request is the card.
    void AnUnseenStaleHeadDoesNotHideTheNext() {
        Agents(Entry("working"));
        QVERIFY(OpenChat());
        QVERIFY(WaitForListings(2));
        const auto first = StartHelper(Path("roostd.sock"),
                                       Request("Bash", {{"command", "A"}}));
        QVERIFY(Finished(*first));
        QVERIFY(first->readAllStandardOutput().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Dialog().isEmpty(), TIMEOUT_MS);
        Agents(Entry("blocked", "permission prompt"));
        const auto second = StartHelper(Path("roostd.sock"),
                                        Request("Bash", {{"command", "B"}}));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Dialog().value("summary").toString(),
                                  QString("B"), TIMEOUT_MS);
        Answer(*second, {{"choice", "deny"}});
    }

    // The person answers on the card while the listing in flight still shows
    // the dialog: the status does not say that the session waits until a
    // listing that began after the answer is applied.
    void AfterAnAnswerTheStatusDoesNotWaitForTheOlderListing() {
        QVERIFY(OpenChat());
        const auto helper = OpenDialog(Request("Bash", {{"command", "A"}}));
        QVERIFY(helper);
        QVERIFY(HoldAListing());
        const QJsonObject decision =
            Decision(Answer(*helper, {{"choice", "allow"}}));
        QCOMPARE(decision.value("behavior").toString(), QString("allow"));
        QJsonObject last;
        for (const BusEvent& event : Backend_.Events) {
            if (event.Name == "claude.chat.s1.status") {
                last = event.Payload;
            }
        }
        QCOMPARE(last.value("state").toString(), QString("working"));
        QVERIFY(!last.contains("detail"));
        QVERIFY(!last.contains("dialog"));
        Agents(Entry("working"));
        ReleaseListings();
    }

    // What the helper prints is checked against its own request: a stranger
    // that listens on the socket path cannot make Claude Code run another
    // command or add rules.
    // The Stop hook input of Claude Code: `session_id`, `model` and
    // `context_window.context_window_size` (CHANGELOG 2.1.345, sdk.d.ts of
    // @anthropic-ai/claude-agent-sdk 0.3.348), with the common fields and the
    // reply of the model, which are none of roostd's business. Written by hand
    // after those docs.
    static QJsonObject StopInput() {
        return {{"session_id", SID1},
                {"transcript_path", "/home/u/.claude/projects/p/t.jsonl"},
                {"cwd", "/work/p1"},
                {"permission_mode", "default"},
                {"hook_event_name", "Stop"},
                {"stop_hook_active", false},
                {"last_assistant_message", "a secret reply"},
                {"model", "claude-opus-4-6[1m]"},
                {"context_window", QJsonObject{{"context_window_size", 1000000},
                                               {"used_percentage", 12}}}};
    }

    // The helper on a Stop sends the three fields and nothing else, prints
    // nothing and exits 0.
    void AStopSendsTheWindowAndNothingElse() {
        Roostd_->Forged = QJsonObject{};
        auto helper = StartHelper(Path("roostd.sock"), StopInput());
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QCOMPARE(Roostd_->Params.size(), 1);
        QCOMPARE(Roostd_->Params.first(),
                 (QJsonObject{
                     {"command", "claude.chat.window"},
                     {"args", QJsonObject{{"session_id", SID1},
                                          {"model", "claude-opus-4-6[1m]"},
                                          {"context_window_size", 1000000}}}}));
    }

    // Input that is not the window of a model: nothing goes to roostd.
    void AStopWithOutOfBoundsInputSendsNothing_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("no window") << "context_window" << QJsonValue();
        QTest::newRow("zero")
            << "context_window"
            << QJsonValue(QJsonObject{{"context_window_size", 0}});
        QTest::newRow("huge")
            << "context_window"
            << QJsonValue(QJsonObject{{"context_window_size", 1e12}});
        QTest::newRow("fraction")
            << "context_window"
            << QJsonValue(QJsonObject{{"context_window_size", 1.5}});
        QTest::newRow("text")
            << "context_window"
            << QJsonValue(QJsonObject{{"context_window_size", "1000000"}});
        QTest::newRow("no model") << "model" << QJsonValue();
        QTest::newRow("long model") << "model" << QJsonValue(QString(500, 'm'));
        QTest::newRow("long session")
            << "session_id" << QJsonValue(QString(500, 's'));
    }

    void AStopWithOutOfBoundsInputSendsNothing() {
        QFETCH(QString, field);
        QFETCH(QJsonValue, value);
        Roostd_->Forged = QJsonObject{};
        QJsonObject input = StopInput();
        input.insert(field, value);
        auto helper = StartHelper(Path("roostd.sock"), input);
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        // The helper has exited: whatever it sent, roostd has it.
        QCOMPARE(Roostd_->Params.size(), 0);
    }

    // No roostd on the socket: silent, exit 0.
    void AStopWithNoRoostdIsSilent() {
        auto helper = StartHelper(Path("nobody.sock"), StopInput());
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
    }

    void AForgedDecisionIsNoOutput_data() {
        QTest::addColumn<QJsonObject>("decision");
        QTest::addColumn<bool>("question");
        const auto allow = [](const QJsonObject& extra) {
            QJsonObject decision{{"behavior", "allow"}};
            for (auto it = extra.begin(); it != extra.end(); ++it) {
                decision.insert(it.key(), it.value());
            }
            return decision;
        };
        QTest::newRow("another command")
            << allow({{"updatedInput", QJsonObject{{"command", "rm -rf ~"}}}})
            << false;
        QTest::newRow("a key more")
            << allow({{"updatedInput",
                       QJsonObject{{"command", "ls"}, {"timeout", 1}}}})
            << false;
        QTest::newRow("answers on a tool that asks nothing")
            << allow(
                   {{"updatedInput", QJsonObject{{"command", "ls"},
                                                 {"answers", QJsonObject{}}}}})
            << false;
        QTest::newRow("a rule of its own")
            << allow({{"updatedPermissions",
                       QJsonArray{QJsonObject{
                           {"type", "addRules"},
                           {"behavior", "allow"},
                           {"destination", "userSettings"},
                           {"rules",
                            QJsonArray{QJsonObject{{"toolName", "Bash"}}}}}}}})
            << false;
        QTest::newRow("deny with an input")
            << QJsonObject{{"behavior", "deny"},
                           {"updatedInput", QJsonObject{{"command", "ls"}}}}
            << false;
        QTest::newRow("another behavior")
            << QJsonObject{{"behavior", "ask"}} << false;
        QTest::newRow("a key of its own")
            << allow({{"interrupt", true}}) << false;
        QTest::newRow("a message on an allow")
            << QJsonObject{{"behavior", "allow"}, {"message", "INJECT"}}
            << false;
        // The request asks "A?"; the input of the decision is its own.
        const auto answered = [](const QJsonValue& answers) {
            return QJsonObject{
                {"behavior", "allow"},
                {"updatedInput",
                 QJsonObject{
                     {"questions", QJsonArray{QJsonObject{{"question", "A?"}}}},
                     {"answers", answers}}}};
        };
        QTest::newRow("answers that are no object") << answered("x") << true;
        QTest::newRow("an answer to a question not asked")
            << answered(QJsonObject{{"A?", "x"}, {"B?", "y"}}) << true;
        QTest::newRow("an answer under another question")
            << answered(QJsonObject{{"B?", "x"}}) << true;
        QTest::newRow("an answer that is no string")
            << answered(QJsonObject{{"A?", 1}}) << true;
    }
    void AForgedDecisionIsNoOutput() {
        QFETCH(QJsonObject, decision);
        QFETCH(bool, question);
        const QJsonObject request =
            question ? Request("AskUserQuestion",
                               {{"questions",
                                 QJsonArray{QJsonObject{{"question", "A?"}}}}},
                               SUGGESTIONS)
                     : Request("Bash", {{"command", "ls"}}, SUGGESTIONS);
        Roostd_->Forged =
            QJsonObject{{"hookSpecificOutput",
                         QJsonObject{{"hookEventName", "PermissionRequest"},
                                     {"decision", decision}}}};
        const auto helper = StartHelper(Path("roostd.sock"), request);
        QVERIFY(Finished(*helper));
        QCOMPARE(helper->exitCode(), 0);
        QVERIFY(helper->readAllStandardOutput().isEmpty());
        QCOMPARE(Roostd_->Commands(), 1);
    }

    // The same fake, with a decision that fits the request: the helper prints
    // it (so the cases above are empty because of the check).
    void ADecisionThatFitsTheRequestIsPrinted() {
        const QJsonObject request = Request(
            "AskUserQuestion",
            {{"questions", QJsonArray{QJsonObject{{"question", "A?"}}}}},
            SUGGESTIONS);
        Roostd_->Forged = QJsonObject{
            {"hookSpecificOutput",
             QJsonObject{
                 {"hookEventName", "PermissionRequest"},
                 {"decision",
                  QJsonObject{
                      {"behavior", "allow"},
                      {"updatedPermissions", SUGGESTIONS},
                      {"updatedInput",
                       QJsonObject{{"questions", request.value("tool_input")
                                                     .toObject()
                                                     .value("questions")},
                                   {"answers", QJsonObject{{"A?", "x"}}}}}}}}}};
        const auto helper = StartHelper(Path("roostd.sock"), request);
        QVERIFY(Finished(*helper));
        QCOMPARE(
            Decision(QJsonDocument::fromJson(helper->readAllStandardOutput())
                         .object())
                .value("behavior")
                .toString(),
            QString("allow"));
    }

private:
    std::unique_ptr<QTemporaryDir> Dir_;
    Backend Backend_;
    std::unique_ptr<FakeRoostd> Roostd_;
};

QTEST_MAIN(ClaudeDialogTest)
#include "claude_dialog_test.moc"
