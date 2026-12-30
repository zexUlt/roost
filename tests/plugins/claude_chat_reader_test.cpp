// The reading of the chats of the Claude plugin (design.md §7, "Chat Claude"):
// the real claude-adapter over stdio with the test as its roostd (the bus, the
// document of the plugin, session.send), a fake `claude` that prints the
// listing, and tests/helpers/fake_acp_adapter.cpp as the installed adapter,
// which plays the streams of tests/fixtures/claude_acp/. Nothing is
// downloaded, no real adapter and no `claude` run.

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QUuid>

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <memory>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/chat_runtime.hpp"

namespace {

constexpr int TIMEOUT_MS = 15000;
// What the clock of the limits shows (a file of the test, not the machine's).
constexpr qint64 CLOCK = 1'700'000'000;

// What a failed check of a refusal says: which input, how long the answer
// took, and what came back ({"timeout":true} when Await gave up).
QString Failure(qsizetype index, const QElapsedTimer& timer,
                const QJsonObject& response) {
    return QStringLiteral("input %1, after %2 ms: %3")
        .arg(index)
        .arg(timer.elapsed())
        .arg(QString::fromUtf8(
                 QJsonDocument(response).toJson(QJsonDocument::Compact))
                 .left(300));
}
const QString SID1 = QStringLiteral("11111111-1111-4111-8111-111111111111");
const QString SID2 = QStringLiteral("22222222-2222-4222-8222-222222222222");
const QString VERSION = QStringLiteral("9.9.9");
const QByteArray SHA(64, 'a');

struct BusEvent {
    QString Name;
    QJsonObject Payload;
};

QString Munged(const QString& cwd) {
    QString result = cwd;
    for (QChar& c : result) {
        if (c.unicode() >= 128 || !c.isLetterOrNumber()) {
            c = u'-';
        }
    }
    return result;
}

QJsonObject Entry(const QString& id, const QString& state,
                  const QString& sessionId, const QString& cwd = "/work/p1",
                  const QString& waitingFor = {}, const QString& status = {}) {
    QJsonObject entry{{"kind", "background"}, {"id", id},
                      {"name", id},           {"state", state},
                      {"cwd", cwd},           {"sessionId", sessionId}};
    if (!waitingFor.isEmpty()) {
        entry.insert("waitingFor", waitingFor);
    }
    if (!status.isEmpty()) {
        entry.insert("status", status);
    }
    return entry;
}

// The backend and the test as its roostd.
class Backend : public QObject {
public:
    QJsonObject Document{{"chatAdapter", "allowed"}};
    QList<BusEvent> Events;
    // The params of each session.send the backend made.
    QList<QJsonObject> Sends;
    // Not empty: the error that roostd answers session.send with.
    QJsonObject SendError;
    // The index of the session.send (from 0, of those since Sends was
    // cleared) that gets SendError; -1 all of them.
    int SendErrorAt = -1;
    // True: session.send is not answered until Answer.
    bool HoldSends = false;
    QList<QJsonValue> HeldSends;
    void Answer(const QJsonValue& id, const QJsonValue& result) {
        Write({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
    }
    void Fail(const QJsonValue& id, const QJsonObject& error) {
        Write({{"jsonrpc", "2.0"}, {"id", id}, {"error", error}});
    }
    // The session.send that press Enter alone on whatever is shown: a test has
    // none.
    int BareEnters = 0;

    Backend() {
        connect(&Process_, &QProcess::readyReadStandardOutput, this,
                [this] { OnOutput(); });
        // The log of the backend, kept for the tests and still shown.
        connect(&Process_, &QProcess::readyReadStandardError, this, [this] {
            const QByteArray text = Process_.readAllStandardError();
            Log_.append(text);
            fputs(text.constData(), stderr);
        });
    }
    // What the backend wrote to its stderr since Start.
    bool LogHas(const QByteArray& text) const { return Log_.contains(text); }
    qsizetype Count(const QByteArray& text) const { return Log_.count(text); }
    // The lines of the log that hold the text, in order.
    QList<QByteArray> LinesWith(const QByteArray& text) const {
        QList<QByteArray> found;
        for (const QByteArray& line : Log_.split('\n')) {
            if (line.contains(text)) {
                found.append(line);
            }
        }
        return found;
    }
    // The count in the whole log: the backend ends first, so that nothing is
    // still on its way (the log has its own pipe, no other queue is a barrier
    // for it).
    qsizetype CountAtEnd(const QByteArray& text) {
        Stop();
        Log_.append(Process_.readAllStandardError());
        return Log_.count(text);
    }
    ~Backend() override { Stop(); }

    bool Start(const QString& root, const QStringList& flags = {}) {
        Root_ = root;
        QProcessEnvironment environment;
        environment.insert("ROOST_DATA", root + "/data");
        environment.insert("ROOST_CLAUDE_ACP_PIN", root + "/pin.json");
        environment.insert("HOME", root + "/home");
        environment.insert("TMPDIR", root + "/tmp");
        environment.insert("PATH", root + "/home/bin:/usr/bin:/bin");
        environment.insert("CLAUDE_CONFIG_DIR", root + "/config");
        // Without a UTF-8 locale (the Linux CI has none) Qt in the adapter
        // writes four lines of warning to stderr, and they take slots of the
        // cap of the logged lines.
        environment.insert("LC_ALL", "C.UTF-8");
        // Only the adapter of the limits gets it (it runs `claude`).
        environment.insert("ROOST_TEST_MARKER", "backend");
        environment.insert("ROOST_CLAUDE_MANAGED_SETTINGS",
                           root + "/managed/managed-settings.json");
        // The sanitizers of the run go to the backend too: its reports change
        // its exit code, which cleanup() checks.
        for (const char* name :
             {"TSAN_OPTIONS", "ASAN_OPTIONS", "UBSAN_OPTIONS"}) {
            if (qEnvironmentVariableIsSet(name)) {
                environment.insert(name, qEnvironmentVariable(name));
            }
        }
        Process_.setProcessEnvironment(environment);
        Process_.setProcessChannelMode(QProcess::SeparateChannels);
        Buffer_.clear();
        Log_.clear();
        Process_.start(CLAUDE_ADAPTER_PATH,
                       QStringList{"--acp-lock-poll-ms", "50", "--jobs-dir",
                                   root + "/home/jobs", "--poll-ms", "100"} +
                           flags);
        return Process_.waitForStarted(TIMEOUT_MS);
    }

    // stdin closes, as when roostd wants the backend gone.
    void CloseInput() { Process_.closeWriteChannel(); }
    bool Ended() { return Process_.waitForFinished(0); }
    bool EndedWell() {
        return (Process_.state() == QProcess::NotRunning ||
                Process_.waitForFinished(TIMEOUT_MS)) &&
               Process_.exitStatus() == QProcess::NormalExit &&
               Process_.exitCode() == 0;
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

    // commands.run, sent; the id to wait for.
    qint64 Send(const QString& command, const QJsonValue& args) {
        const qint64 id = NextId_++;
        Write({{"jsonrpc", "2.0"},
               {"id", id},
               {"method", "commands.run"},
               {"params", QJsonObject{{"command", command}, {"args", args}}}});
        return id;
    }
    bool Answered(qint64 id) const { return Responses_.contains(id); }
    QJsonObject Await(qint64 id) {
        return QTest::qWaitFor([&] { return Responses_.contains(id); },
                               TIMEOUT_MS)
                   ? Responses_.take(id)
                   : QJsonObject{{"timeout", true}};
    }
    QJsonObject Run(const QString& command, const QJsonValue& args) {
        return Await(Send(command, args));
    }
    static QJsonObject Session(const QString& session) {
        return QJsonObject{{"session", session}};
    }
    // As a window with the status line on: the open, then the width of its
    // column, which is what runs the command.
    QJsonObject Open(const QString& session = "s1") {
        const QJsonObject answer = OpenWithNoStatusLine(session);
        if (answer.contains("result")) {
            Run("claude.chat.columns",
                QJsonObject{{"session", session}, {"columns", 80}});
        }
        return answer;
    }
    QJsonObject OpenWithNoStatusLine(const QString& session = "s1") {
        return Run("claude.chat.open", Session(session));
    }
    QJsonObject Close(const QString& session = "s1") {
        return Run("claude.chat.close", Session(session));
    }

    // A notification of the bus to the backend, as roostd sends one.
    void Event(const QString& name, const QJsonObject& payload) {
        Write({{"jsonrpc", "2.0"},
               {"method", "bus.event"},
               {"params", QJsonObject{{"subscription", "s1"},
                                      {"name", name},
                                      {"payload", payload}}}});
    }

    QList<QJsonObject> Of(const QString& name) const {
        QList<QJsonObject> found;
        for (const BusEvent& event : Events) {
            if (event.Name == name) {
                found.append(event.Payload);
            }
        }
        return found;
    }
    // `state` of the last status event of s1; empty before the first.
    QString LastStatus() const {
        const QList<QJsonObject> events = Of("claude.chat.s1.status");
        return events.isEmpty() ? QString()
                                : events.last().value("state").toString();
    }
    bool WaitFor(const QString& name, qsizetype count) {
        return QTest::qWaitFor([&] { return Of(name).size() >= count; },
                               TIMEOUT_MS);
    }
    QString Describe() const {
        QStringList names;
        for (const BusEvent& event : Events) {
            names.append(event.Name);
        }
        return names.join(' ');
    }

private:
    QByteArray Log_;
    void Write(const QJsonObject& message) {
        Process_.write(QJsonDocument(message).toJson(QJsonDocument::Compact) +
                       '\n');
        // QProcess writes one pipe buffer per event, and qWaitFor sleeps
        // between events: a message of megabytes would take seconds to go.
        while (Process_.bytesToWrite() > 0 &&
               Process_.waitForBytesWritten(TIMEOUT_MS)) {
        }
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
        if (method.isEmpty()) {
            Responses_.insert(id.toInteger(), message);
        } else if (method == "bus.subscribe") {
            Answer(id, QJsonObject{{"subscription", "s1"}});
        } else if (method == "store.get") {
            Answer(id, QJsonObject{{"document", Document}});
        } else if (method == "store.patch") {
            Answer(id, QJsonValue());
        } else if (method == "session.send") {
            Sends.append(params);
            if (!params.contains("paste") &&
                params.value("keys").toArray().contains("Enter")) {
                ++BareEnters;
            }
            if (HoldSends) {
                HeldSends.append(id);
            } else if (SendError.isEmpty() ||
                       (SendErrorAt >= 0 && Sends.size() - 1 != SendErrorAt)) {
                Answer(id, QJsonValue());
            } else {
                Write({{"jsonrpc", "2.0"}, {"id", id}, {"error", SendError}});
            }
        } else if (method == "bus.publish") {
            Events.append({params.value("name").toString(),
                           params.value("payload").toObject()});
        }
    }

    QString Root_;
    QProcess Process_;
    QByteArray Buffer_;
    QHash<qint64, QJsonObject> Responses_;
    qint64 NextId_ = 1;
};

QList<QJsonObject> ReadLines(const QString& path) {
    QList<QJsonObject> lines;
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        for (const QByteArray& line : file.readAll().split('\n')) {
            if (!line.isEmpty()) {
                lines.append(QJsonDocument::fromJson(line).object());
            }
        }
    }
    return lines;
}

QString ItemIds(const QJsonArray& items) {
    QStringList ids;
    for (const QJsonValue& item : items) {
        ids.append(item.toObject().value("id").toString());
    }
    return ids.join(',');
}

}  // namespace

class ClaudeChatReaderTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& relative) const {
        return Dir_->filePath(relative);
    }
    QString Control(const QString& file) const {
        return Path("config/fake-acp/" + file);
    }
    static QString Transcript(const QString& root, const QString& sid,
                              const QString& cwd = "/work/p1") {
        return root + "/config/projects/" + Munged(cwd) + "/" + sid + ".jsonl";
    }

    void WriteFile(const QString& path, const QByteArray& content) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(content);
    }

    void Agents(const QList<QJsonObject>& entries) {
        QJsonArray array;
        for (const QJsonObject& entry : entries) {
            array.append(entry);
        }
        // Written whole in one rename: the poll never reads half of it.
        WriteFile(Path("agents.json.tmp"),
                  QJsonDocument(array).toJson(QJsonDocument::Compact));
        QVERIFY(QFile::remove(Path("agents.json")) ||
                !QFileInfo::exists(Path("agents.json")));
        QVERIFY(QFile::rename(Path("agents.json.tmp"), Path("agents.json")));
    }

    // The n-th read of the session does steps[min(n, last)].
    void Script(const QString& sid, const QJsonArray& steps) {
        WriteFile(Control(sid + ".json"),
                  QJsonDocument(QJsonObject{{"steps", steps}})
                      .toJson(QJsonDocument::Compact));
    }
    static QJsonObject Play(const QString& file, int group = 0) {
        return {{"file", file}, {"group", group}};
    }

    // A transcript that exists (its content is for the adapter, not for us).
    void Touch(const QString& sid, const QString& content = "{}\n",
               const QString& cwd = "/work/p1") {
        const QString path = Transcript(Dir_->path(), sid, cwd);
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write(content.toUtf8());
    }

    // A status line script: keeps its stdin, logs $COLUMNS once a run, then
    // does `body`. The stdin is renamed into place, so that a reader never
    // sees the file truncated or half written.
    // With `logFirst` the run is logged before its stdin lands: the stdin that
    // a test sees then has its run in the log already.
    void WriteStatusScript(const QString& name, const QString& body,
                           bool logFirst = false) {
        const QString log = QStringLiteral("echo \"$COLUMNS\" >> \"%1\"\n")
                                .arg(Path("status-runs.log"));
        const QString keep =
            QStringLiteral("cat > \"%1.tmp\" && mv \"%1.tmp\" \"%1\"\n")
                .arg(Path("status-stdin.json"));
        WriteFile(
            Path(name),
            ("#!/bin/sh\n" + (logFirst ? log + keep : keep + log) + body + "\n")
                .toUtf8());
        QVERIFY(QFile::setPermissions(Path(name), QFileDevice::ReadOwner |
                                                      QFileDevice::WriteOwner |
                                                      QFileDevice::ExeOwner));
    }
    // The `statusLine` of a settings file.
    void WriteStatusSetting(const QString& relative, const QString& command,
                            int refreshInterval = 0) {
        QJsonObject line{{"type", "command"}, {"command", command}};
        if (refreshInterval > 0) {
            line.insert("refreshInterval", refreshInterval);
        }
        WriteFile(Path(relative),
                  QJsonDocument(QJsonObject{{"statusLine", line}}).toJson());
    }
    // The lines of the log, one a run of the status line command.
    QStringList StatusRuns() const {
        QFile log(Path("status-runs.log"));
        if (!log.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts);
    }
    QJsonObject StatusStdin() const {
        QFile file(Path("status-stdin.json"));
        return file.open(QIODevice::ReadOnly)
                   ? QJsonDocument::fromJson(file.readAll()).object()
                   : QJsonObject{};
    }
    // The rows of the last status event of s1.
    QJsonArray StatusRows() const {
        const QList<QJsonObject> events = Backend_.Of("claude.chat.s1.status");
        return events.isEmpty() ? QJsonArray{}
                                : events.last()
                                      .value("statusLine")
                                      .toObject()
                                      .value("rows")
                                      .toArray();
    }
    // The text of the first row of the status line; empty with no row.
    QString StatusText() const {
        QString text;
        for (const QJsonValue& span : StatusRows().first().toArray()) {
            text += span.toObject().value("t").toString();
        }
        return text;
    }
    // A write of the assistant to the transcript: a new message.
    void AnAssistantMessage(const QString& cwd = "/work/p1") {
        Touch(SID1,
              "{\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{"
              "\"input_tokens\":6,\"cache_creation_input_tokens\":1000,"
              "\"cache_read_input_tokens\":19000,\"output_tokens\":7}},"
              "\"type\":\"assistant\"}\n",
              cwd);
    }

    // The lines [first, first + count) of the record of skill listings
    // (tests/fixtures/claude_acp/skill_listing.jsonl), newline included.
    static QByteArray SkillListings(int first, int count) {
        QFile fixture(QStringLiteral(FIXTURES_DIR) +
                      "/claude_acp/skill_listing.jsonl");
        if (!fixture.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray lines;
        const QList<QByteArray> all = fixture.readAll().split('\n');
        for (int i = first; i < first + count; ++i) {
            lines += all.value(i) + '\n';
        }
        return lines;
    }
    QJsonArray CommandList(const QString& session = "s1") {
        return Backend_.Run("claude.chat.commands", Backend::Session(session))
            .value("result")
            .toObject()
            .value("commands")
            .toArray();
    }
    QStringList CommandNames(const QString& session = "s1") {
        QStringList names;
        for (const QJsonValue& command : CommandList(session)) {
            names.append(command.toObject().value("name").toString());
        }
        return names;
    }
    QJsonObject CommandNamed(const QString& name,
                             const QString& session = "s1") {
        for (const QJsonValue& command : CommandList(session)) {
            if (command.toObject().value("name") == name) {
                return command.toObject();
            }
        }
        return {};
    }

    QList<QJsonObject> AcpRequests(const QString& method = {}) const {
        QList<QJsonObject> found;
        for (const QJsonObject& line : ReadLines(Control("requests.ndjson"))) {
            if (method.isEmpty() || line.value("method").toString() == method) {
                found.append(line);
            }
        }
        return found;
    }
    qsizetype Reads() const { return AcpRequests("_session/read").size(); }
    qsizetype ReadsOf(const QString& sid) const {
        qsizetype count = 0;
        for (const QJsonObject& request : AcpRequests("_session/read")) {
            count +=
                request.value("params").toObject().value("sessionId") == sid;
        }
        return count;
    }
    // The answer of the fake adapter to `quota/status`: the n-th request does
    // steps[min(n, last)].
    void Quota(const QJsonArray& steps, const QString& newSession = {},
               const QJsonObject& more = {}) {
        QJsonObject control = more;
        control.insert("steps", steps);
        control.insert("newSession", newSession);
        WriteFile(Control("quota.json"),
                  QJsonDocument(control).toJson(QJsonDocument::Compact));
    }
    // The pools of an answer: the plan pool with the two windows, then a pool
    // of a model that has a `seven_day` meter too.
    static QJsonObject Pools(double fiveHour, double sevenDay,
                             qint64 resetsIn = 7200) {
        const auto at = [&](qint64 seconds) {
            return QDateTime::fromSecsSinceEpoch(CLOCK + seconds,
                                                 QTimeZone::utc())
                .toString(Qt::ISODate);
        };
        return {
            {"pools",
             QJsonArray{
                 QJsonObject{
                     {"poolId", "plan"},
                     {"meters",
                      QJsonArray{
                          QJsonObject{{"meterId", "five_hour"},
                                      {"usedPercent", fiveHour},
                                      {"resetsAt", at(resetsIn)}},
                          QJsonObject{{"meterId", "seven_day"},
                                      {"usedPercent", sevenDay},
                                      {"resetsAt", at(resetsIn * 10)}}}}},
                 // After the plan: it must not take its place.
                 QJsonObject{{"poolId", "seven_day_opus"},
                             {"meters", QJsonArray{QJsonObject{
                                            {"meterId", "seven_day"},
                                            {"usedPercent", 99},
                                            {"resetsAt", at(resetsIn)}}}}}}}};
    }
    // The shape of dist/quota-status.js (claude-agent-acp 0.117.1) for a plan
    // meter that has neither `usedPercent` nor `resetsAt`: the pool is there
    // and gives no window. (An account with no plan answers `pools: []`, not
    // this: the adapter builds a pool only from a `rate_limit_event` or a read
    // of the usage.)
    static QJsonObject PlanWithoutWindows() {
        return {{"pools", QJsonArray{QJsonObject{
                              {"poolId", "plan"},
                              {"label", "Plan usage"},
                              {"state", "available"},
                              {"meters",
                               QJsonArray{QJsonObject{{"meterId", "five_hour"},
                                                      {"label", "5-hour limit"},
                                                      {"window", "PT5H"}}}}}}}};
    }
    static QJsonObject Step(const QJsonObject& pools,
                            const QJsonObject& push = {}) {
        QJsonObject step = pools;
        if (!push.isEmpty()) {
            step.insert("push", push);
        }
        return step;
    }
    // What the status line command last read as `rate_limits`.
    QJsonObject LimitsOnStdin() const {
        return StatusStdin().value("rate_limits").toObject();
    }
    QJsonObject LastStatusObject() const {
        const QList<QJsonObject> events = Backend_.Of("claude.chat.s1.status");
        return events.isEmpty() ? QJsonObject() : events.last();
    }

    double FiveHourOnStdin() const {
        return LimitsOnStdin()
            .value("five_hour")
            .toObject()
            .value("used_percentage")
            .toDouble(-1);
    }

    // Of the second adapter, the one of the limits (the fake keeps its own
    // files).
    QList<QJsonObject> QuotaRequests(const QString& method) const {
        QList<QJsonObject> found;
        for (const QJsonObject& line :
             ReadLines(Control("quota-requests.ndjson"))) {
            if (line.value("method").toString() == method) {
                found.append(line);
            }
        }
        return found;
    }
    // When each `quota/status` came, in ms of the machine's clock.
    QList<qint64> StatusTimes() const {
        QList<qint64> times;
        for (const QJsonObject& line :
             ReadLines(Control("quota-status-times.ndjson"))) {
            times.append(line.value("at").toInteger());
        }
        return times;
    }
    QList<QJsonObject> QuotaStarts() const {
        return ReadLines(Control("quota-starts.ndjson"));
    }
    QList<QJsonObject> Starts() const {
        return ReadLines(Control("starts.ndjson"));
    }
    bool WaitForReads(qsizetype count) {
        return QTest::qWaitFor([&] { return Reads() >= count; }, TIMEOUT_MS);
    }
    qsizetype AgentsRuns() const {
        qsizetype runs = 0;
        QFile log(Path("calls.log"));
        if (log.open(QIODevice::ReadOnly)) {
            for (const QByteArray& line : log.readAll().split('\n')) {
                runs += line.startsWith("agents");
            }
        }
        return runs;
    }

    // state.json of the session s1, which went on in the transcript `sid`.
    void ResumedAs(const QString& sid) {
        WriteFile(Path("home/jobs/s1/state.json"),
                  QJsonDocument(QJsonObject{{"sessionId", SID1},
                                            {"resumeSessionId", sid}})
                      .toJson(QJsonDocument::Compact));
    }

    // The limits run on the clock of a file (Clock below), not the machine's.
    bool StartBackend(const QStringList& flags = {}) {
        SetClock(CLOCK);
        return Backend_.Start(
            Dir_->path(),
            flags + QStringList{"--quota-clock-file", Path("clock")});
    }
    // The second that is now for the limits; written whole in one rename.
    void SetClock(qint64 seconds) {
        WriteFile(Path("clock.tmp"), QByteArray::number(seconds));
        QVERIFY(QFile::remove(Path("clock")) ||
                !QFileInfo::exists(Path("clock")));
        QVERIFY(QFile::rename(Path("clock.tmp"), Path("clock")));
    }

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        Backend_.Events.clear();
        Backend_.Sends.clear();
        Backend_.BareEnters = 0;
        Backend_.SendError = {};
        Backend_.SendErrorAt = -1;
        Backend_.HoldSends = false;
        Backend_.HeldSends.clear();
        Backend_.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(QDir().mkpath(Path("home/bin")));
        QVERIFY(QDir().mkpath(Path("tmp")));
        QVERIFY(QDir().mkpath(Path("config/projects")));
        // Claude Code runs no status line in a folder it does not trust; the
        // sessions of these tests are in trusted ones.
        WriteFile(
            Path("config/.claude.json"),
            QJsonDocument(
                QJsonObject{
                    {"projects",
                     QJsonObject{
                         {"/work/p1",
                          QJsonObject{{"hasTrustDialogAccepted", true}}},
                         {"/work/p2",
                          QJsonObject{{"hasTrustDialogAccepted", true}}}}}})
                .toJson());
        // The installed adapter of the pinned version: no network.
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
        // A fake `claude`: logs its arguments, prints agents.json for `agents`,
        // and waits while agents.hold exists. The run that finds
        // agents.hold.once takes it as agents.held, keeps the listing it saw
        // at its start and prints it when agents.held is removed.
        WriteFile(Path("home/bin/claude"),
                  QStringLiteral("#!/bin/sh\n"
                                 "echo \"$@\" >> \"%1/calls.log\"\n"
                                 "if [ \"$1\" = agents ]; then\n"
                                 "  snap=$(cat \"%1/agents.json\")\n"
                                 "  if mv \"%1/agents.hold.once\" "
                                 "\"%1/agents.held\" 2>/dev/null; then\n"
                                 "    while [ -f \"%1/agents.held\" ]; do "
                                 "sleep 0.05; done\n"
                                 "    echo \"$snap\"; exit 0\n"
                                 "  fi\n"
                                 "  while [ -f \"%1/agents.hold\" ]; do sleep "
                                 "0.05; done\n"
                                 "  cat \"%1/agents.json\"\n"
                                 "fi\n")
                      .arg(Dir_->path())
                      .toUtf8());
        QVERIFY(QFile::setPermissions(Path("home/bin/claude"),
                                      QFileDevice::ReadOwner |
                                          QFileDevice::WriteOwner |
                                          QFileDevice::ExeOwner));
        Agents({Entry("s1", "working", SID1)});
        Script(SID1, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID1);
    }

    void cleanup() {
        Backend_.Stop();
        Backend_.Events.clear();
        // No test kills the backend: a crash or a report of a sanitizer in it
        // fails the test.
        QVERIFY(Backend_.EndedWell());
        QCOMPARE(Backend_.BareEnters, 0);
    }

    // open waits for the first listing; a session that the listing lacks is
    // InvalidParams.
    void OpenWaitsForTheListing() {
        WriteFile(Path("agents.hold"), "");
        QVERIFY(StartBackend());
        const qint64 id =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // The run of `claude agents` is going and held: nothing can answer.
        QVERIFY(QTest::qWaitFor([&] { return AgentsRuns() >= 1; }, TIMEOUT_MS));
        QVERIFY(!Backend_.Answered(id));
        QVERIFY(QFile::remove(Path("agents.hold")));
        const QJsonObject opened = Backend_.Await(id);
        QVERIFY2(opened.contains("result"),
                 QJsonDocument(opened).toJson().constData());
        const QJsonObject missing = Backend_.Open("nope");
        QCOMPARE(missing.value("error").toObject().value("code").toInt(),
                 -32602);
        // Not an id the bus can name, and the name of the event of the agent.
        QCOMPARE(Backend_.Open("runtime")
                     .value("error")
                     .toObject()
                     .value("code")
                     .toInt(),
                 -32602);
        QCOMPARE(Backend_.Open("a.b")
                     .value("error")
                     .toObject()
                     .value("code")
                     .toInt(),
                 -32602);
    }

    void OpenGivesTheSnapshot() {
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
        QCOMPARE(result.value("more").toBool(), false);
        QCOMPARE(result.value("status").toObject().value("state").toString(),
                 "working");
        QVERIFY(!result.value("status").toObject().contains("problem"));
        QCOMPARE(result.value("runtime").toObject().value("state").toString(),
                 "ready");
        QVERIFY(result.contains("rev"));
        // The snapshot is the answer; no event repeats it.
        QVERIFY(Backend_.Of("claude.chat.s1.reset").isEmpty());
        QCOMPARE(Reads(), 1);
    }

    void AWriteReadsByTheCursor() {
        Script(SID1, QJsonArray{Play("tail.updates.ndjson", 0),
                                Play("tail.updates.ndjson", 1)});
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,toolu-2");
        QCOMPARE(result.value("items")
                     .toArray()
                     .at(1)
                     .toObject()
                     .value("status")
                     .toString(),
                 "pending");
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.items", 1),
                 qUtf8Printable(Backend_.Describe()));
        const QJsonObject event = Backend_.Of("claude.chat.s1.items").first();
        QCOMPARE(ItemIds(event.value("items").toArray()), "toolu-2,c2");
        QCOMPARE(event.value("items")
                     .toArray()
                     .at(0)
                     .toObject()
                     .value("status")
                     .toString(),
                 "completed");
        QVERIFY(event.value("rev").toInteger() >
                result.value("rev").toInteger());
        const QList<QJsonObject> reads = AcpRequests("_session/read");
        QCOMPARE(reads.size(), 2);
        const QJsonObject from = reads.at(1)
                                     .value("params")
                                     .toObject()
                                     .value("replayFrom")
                                     .toObject();
        QCOMPARE(from.value("type").toString(), "cursor");
        QCOMPARE(from.value("cursorId").toString(), "cursor-0");
    }

    // A record type the scan does not know reaches the log of the backend,
    // with its name.
    void AnUnknownRecordTypeIsInTheLogOfTheBackend() {
        Script(SID1, QJsonArray{Play("plain_turn.updates.ndjson", 0)});
        Touch(SID1, "{\"type\":\"future-kind\"}\n");
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("record type \"future-kind\" is not known"),
            TIMEOUT_MS);
    }

    // The same kind in two chats is one line in the log of the backend.
    void AnUnknownKindIsInTheLogOnceForTwoChats() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson", 0)});
        Script(SID1, QJsonArray{Play("plain_turn.updates.ndjson", 0)});
        Touch(SID1, "{\"type\":\"future-kind\"}\n");
        // "barrier-kind" is only in the second chat, after "future-kind": the
        // same pass of the scan logs both in that order, so once its line is
        // in the log, a repeated "future-kind" line would be there too.
        Touch(SID2,
              "{\"type\":\"future-kind\"}\n{\"type\":\"barrier-kind\"}\n");
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open("s1").contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("record type \"future-kind\" is not known"),
            TIMEOUT_MS);
        QVERIFY(Backend_.Open("s2").contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("record type \"barrier-kind\" is not known"),
            TIMEOUT_MS);
        QCOMPARE(Backend_.Count("record type \"future-kind\" is not known"), 1);
    }

    // A prompt sent during a turn is in the transcript as an attachment, which
    // the adapter does not give: the backend puts it in its place, in a read
    // by a cursor and in the read from the start after a close.
    void AQueuedPromptIsShownInItsPlace() {
        const QString stream = "queued_prompt.updates.ndjson";
        Script(SID1,
               QJsonArray{Play(stream, 0), Play(stream, 1), Play(stream, 2)});
        QFile transcript(QStringLiteral(FIXTURES_DIR) +
                         "/claude_acp/queued_prompt.jsonl");
        QVERIFY(transcript.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = transcript.readAll().split('\n');
        // The records the first read knows, then the rest with the prompts.
        Touch(SID1, QString::fromUtf8(lines[0] + '\n' + lines[1] + '\n'));
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,toolu-2");
        QByteArray rest;
        for (int i = 2; i < 13; ++i) {
            rest += lines[i] + '\n';
        }
        Touch(SID1, QString::fromUtf8(rest));
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.items", 1),
                 qUtf8Printable(Backend_.Describe()));
        const QJsonArray changed = Backend_.Of("claude.chat.s1.items")
                                       .first()
                                       .value("items")
                                       .toArray();
        QCOMPARE(ItemIds(changed), "toolu-2,c2,toolu-3,c4,c5,c6");
        QCOMPARE(changed.at(1).toObject().value("kind").toString(), "user");
        QCOMPARE(changed.at(1).toObject().value("text").toString(),
                 "Queued while working.");
        QCOMPARE(changed.at(4).toObject().value("text").toString(), "[image]");
        // The list that a read from the start gives is the same one.
        QVERIFY(Backend_.Close().contains("result"));
        const QJsonObject again = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()),
                 "c0,toolu-2,c2,toolu-3,c4,c5,c6");
        QCOMPARE(again.value("items").toArray().at(2).toObject().value("text"),
                 "Queued while working.");
    }

    // A prompt that waits in the queue of Claude Code is in the `queued` of
    // the status from its `enqueue`; it leaves it in the same read that brings
    // the message, which is then in the items once.
    void AWaitingPromptIsInTheStatusUntilItsMessageComes() {
        const QString stream = "queued_waiting.updates.ndjson";
        Script(SID1, QJsonArray{Play(stream, 0), Play(stream, 1)});
        QFile transcript(QStringLiteral(FIXTURES_DIR) +
                         "/claude_acp/queued_waiting.jsonl");
        QVERIFY(transcript.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = transcript.readAll().split('\n');
        // The first read: the prompt, the call and the `enqueue`.
        Touch(SID1, QString::fromUtf8(lines[0] + '\n' + lines[1] + '\n' +
                                      lines[2] + '\n'));
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        const QJsonArray waiting =
            result.value("status").toObject().value("queued").toArray();
        QCOMPARE(waiting.size(), 1);
        QCOMPARE(waiting.at(0).toObject().value("text").toString(),
                 "Queued while working.");
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,toolu-2");
        // The read by the cursor: the result, the `remove`, the attachment.
        Touch(SID1, QString::fromUtf8(lines[3] + '\n' + lines[4] + '\n' +
                                      lines[5] + '\n' + lines[6] + '\n'));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.chat.s1.status").isEmpty() &&
                !Backend_.Of("claude.chat.s1.status").last().contains("queued"),
            TIMEOUT_MS);
        // The message is in the items of the same read, once.
        QTRY_VERIFY_WITH_TIMEOUT(!Backend_.Of("claude.chat.s1.items").isEmpty(),
                                 TIMEOUT_MS);
        int users = 0;
        for (const QJsonObject& event : Backend_.Of("claude.chat.s1.items")) {
            for (const QJsonValue item : event.value("items").toArray()) {
                users += item.toObject().value("text").toString() ==
                         "Queued while working.";
            }
        }
        QCOMPARE(users, 1);
        // The status lost the prompt after the items brought the message: no
        // moment shows neither.
        qsizetype message = -1;
        qsizetype gone = -1;
        for (qsizetype i = 0; i < Backend_.Events.size(); ++i) {
            const BusEvent& event = Backend_.Events.at(i);
            if (event.Name == "claude.chat.s1.items" && message < 0 &&
                QJsonDocument(event.Payload)
                    .toJson()
                    .contains("Queued while working.")) {
                message = i;
            }
            if (event.Name == "claude.chat.s1.status" && gone < 0 &&
                !event.Payload.contains("queued")) {
                gone = i;
            }
        }
        QVERIFY(message >= 0);
        QVERIFY(gone > message);
    }

    // The function that gives the queued prompts is called when the read is
    // sent, not when it is queued: the scan then sees what the adapter sees.
    void QueuedPromptsAreAskedWhenTheReadIsSent() {
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "go"}}});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        QProcessEnvironment environment;
        environment.insert("CLAUDE_CONFIG_DIR", Path("config"));
        roost::claude::AcpReader reader(
            [&] {
                return std::optional(
                    roost::claude::AcpStart{.Program = FAKE_ACP_PATH,
                                            .Version = VERSION,
                                            .Environment = environment});
            },
            {});
        bool firstDone = false;
        bool secondDone = false;
        int asked = 0;
        reader.Read(SID1, {},
                    [&](roost::claude::AcpRead) { firstDone = true; });
        // The read of s1 is sent and stands at the gate.
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID1) == 1, TIMEOUT_MS);
        reader.Read(
            SID2,
            [&] {
                ++asked;
                return std::vector<roost::claude::QueuedPrompt>{};
            },
            [&](roost::claude::AcpRead) { secondDone = true; });
        // The loop handles what the adapter sent since: the read of s2 has
        // been queued for all of it.
        QCoreApplication::processEvents();
        QCOMPARE(asked, 0);
        QCOMPARE(ReadsOf(SID2), 0);
        WriteFile(Control("go"), "");
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID2) == 1, TIMEOUT_MS);
        QCOMPARE(asked, 1);
        QTRY_VERIFY_WITH_TIMEOUT(firstDone && secondDone, TIMEOUT_MS);
        QCOMPARE(asked, 1);
    }

    // End to end through the backend. It does not prove the order by itself
    // (the read of s2 may be queued later than the file is written, and then
    // it is green without the fix): QueuedPromptsAreAskedWhenTheReadIsSent
    // does.
    void AReadThatWaitsSeesTheFileAsItIsWhenSent() {
        const QString stream = "queued_prompt.updates.ndjson";
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "go"}}});
        Script(SID2, QJsonArray{Play(stream, 2)});
        QFile transcript(QStringLiteral(FIXTURES_DIR) +
                         "/claude_acp/queued_prompt.jsonl");
        QVERIFY(transcript.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = transcript.readAll().split('\n');
        Touch(SID2, QString::fromUtf8(lines[0] + '\n' + lines[1] + '\n'));
        QVERIFY(StartBackend());
        const qint64 first =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // The read of s1 is sent and stands at the gate.
        QVERIFY(WaitForReads(1));
        const qint64 second =
            Backend_.Send("claude.chat.open", Backend::Session("s2"));
        // The backend handles its requests in order, but the read of s2 is
        // queued on a later pass of its loop: this only gives it time to.
        QVERIFY(Backend_.Open("nope").contains("error"));
        QCOMPARE(Reads(), 1);
        QByteArray rest;
        for (int i = 2; i < 13; ++i) {
            rest += lines[i] + '\n';
        }
        Touch(SID2, QString::fromUtf8(rest));
        WriteFile(Control("go"), "");
        QVERIFY(Backend_.Await(first).contains("result"));
        const QJsonObject result =
            Backend_.Await(second).value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()),
                 "c0,toolu-2,c2,toolu-3,c4,c5,c6");
    }

    // -32002: an empty chat without a problem; the file that comes later gives
    // items.
    void AFileThatComesAfterOpen() {
        QVERIFY(QDir().rmdir(Path("config/projects")) ||
                QDir(Path("config/projects")).removeRecursively());
        QVERIFY(QDir().mkpath(Path("config/projects")));
        Script(
            SID1,
            QJsonArray{QJsonObject{{"error", QJsonObject{{"code", -32002},
                                                         {"message", "none"}}}},
                       Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(result.value("items").toArray().size(), 0);
        QVERIFY(!result.value("status").toObject().contains("problem"));
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.items", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(ItemIds(Backend_.Of("claude.chat.s1.items")
                             .first()
                             .value("items")
                             .toArray()),
                 "c0,c1");
        QVERIFY(Backend_.Of("claude.chat.s1.status").isEmpty());
    }

    // A chat that has no file is woken by its own directory only, not by
    // every write of the sessions that have one.
    void AChatWithNoFileIgnoresTheFilesOfOthers() {
        // init() gave s1 a file: it has none here.
        QVERIFY(QDir(Path("config/projects")).removeRecursively());
        QVERIFY(QDir().mkpath(Path("config/projects")));
        Agents({Entry("s1", "working", SID1),
                Entry("s2", "working", SID2, "/work/p2")});
        Script(SID1, QJsonArray{QJsonObject{
                         {"error", QJsonObject{{"code", -32002},
                                               {"message", "none"}}}}});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        // There before the start: its directory is not created under s1.
        Touch(SID2, "{}\n", "/work/p2");
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open("s1").contains("result"));
        QVERIFY(Backend_.Open("s2").contains("result"));
        QCOMPARE(ReadsOf(SID1), 1);
        // One write at a time: the read it brings is the barrier that the
        // watcher has handled it.
        for (int write = 1; write <= 5; ++write) {
            Touch(SID2, "{}\n", "/work/p2");
            QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID2) >= 1 + write, TIMEOUT_MS);
        }
        QCOMPARE(ReadsOf(SID1), 1);
    }

    void InvalidCursorReadsFromTheStart() {
        Script(SID1,
               QJsonArray{Play("plain_turn.updates.ndjson"),
                          QJsonObject{{"invalidCursor", true},
                                      {"file", "tool_call.updates.ndjson"}},
                          Play("tool_call.updates.ndjson")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(ItemIds(Backend_.Of("claude.chat.s1.reset")
                             .first()
                             .value("items")
                             .toArray()),
                 "toolu-2");
        const QList<QJsonObject> reads = AcpRequests("_session/read");
        QCOMPARE(reads.size(), 3);
        QCOMPARE(reads.at(2)
                     .value("params")
                     .toObject()
                     .value("replayFrom")
                     .toObject()
                     .value("type")
                     .toString(),
                 "start");
    }

    // history_read_failed is a problem even with retryable; the next good read
    // takes it away.
    void AnUnreadableFileIsAProblem() {
        Script(
            SID1,
            QJsonArray{
                Play("plain_turn.updates.ndjson"),
                QJsonObject{
                    {"error",
                     QJsonObject{
                         {"code", -32603},
                         {"message", "cannot read the transcript"},
                         {"data", QJsonObject{{"reason", "history_read_failed"},
                                              {"retryable", true}}}}}},
                Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(Backend_.Of("claude.chat.s1.status")
                     .first()
                     .value("problem")
                     .toString(),
                 "cannot read the transcript");
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 2),
                 qUtf8Printable(Backend_.Describe()));
        QVERIFY(
            !Backend_.Of("claude.chat.s1.status").at(1).contains("problem"));
    }

    // "History changed during the read" is retryable without a reason: no
    // problem, the next change reads again.
    void ARetryableRaceIsNoProblem() {
        Script(
            SID1,
            QJsonArray{
                Play("plain_turn.updates.ndjson"),
                QJsonObject{
                    {"error",
                     QJsonObject{{"code", -32603},
                                 {"message",
                                  "History changed during the "
                                  "read"},
                                 {"data", QJsonObject{{"retryable", true}}}}}},
                Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY(WaitForReads(2));
        Touch(SID1);
        QVERIFY(WaitForReads(3));
        QVERIFY2(Backend_.Of("claude.chat.s1.status").isEmpty(),
                 qUtf8Printable(Backend_.Describe()));
        // An error drops the updates of the read, not the cursor.
        const QList<QJsonObject> reads = AcpRequests("_session/read");
        QCOMPARE(reads.size(), 3);
        QCOMPARE(reads.at(2)
                     .value("params")
                     .toObject()
                     .value("replayFrom")
                     .toObject()
                     .value("type")
                     .toString(),
                 "cursor");
    }

    // A line over 16 MiB is a problem of the session, not a crash: the reader
    // goes on after any number of them, and the session is read again once the
    // file is another one.
    void AHugeLineIsNoCrash() {
        const QJsonObject giant{{"giant", true}};
        Script(SID1, QJsonArray{giant, giant, giant, giant,
                                Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        for (int i = 0; i < 4; ++i) {
            const QJsonObject result =
                Backend_.Open().value("result").toObject();
            QCOMPARE(
                result.value("status").toObject().value("problem").toString(),
                "an update is larger than 16 MiB");
            QVERIFY(Backend_.Close().contains("result"));
        }
        // The fifth open reads for good.
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
        for (const QJsonObject& runtime : Backend_.Of("claude.chat.runtime")) {
            QCOMPARE(runtime.value("state").toString(), "ready");
        }
    }

    void AHugeLineBlocksTheSessionUntilTheFileIsReplaced() {
        Script(SID1, QJsonArray{QJsonObject{{"giant", true}},
                                Play("plain_turn.updates.ndjson")});
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID2, QJsonArray{Play("tool_call.updates.ndjson"),
                                Play("tool_call.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(result.value("status").toObject().value("problem").toString(),
                 "an update is larger than 16 MiB");
        QVERIFY(Backend_.Open("s2").contains("result"));
        QCOMPARE(Reads(), 2);
        // The same file written to: not read again. The other session is the
        // barrier: its read comes after the one this would have been.
        Touch(SID1);
        Touch(SID2);
        QVERIFY(WaitForReads(3));
        QCOMPARE(Reads(), 3);
        // Another file in its place.
        WriteFile(Path("replacement.jsonl"), "{}\n");
        // rename(2) replaces the file in one step, as an editor does.
        QCOMPARE(
            ::rename(
                QFile::encodeName(Path("replacement.jsonl")).constData(),
                QFile::encodeName(Transcript(Dir_->path(), SID1)).constData()),
            0);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(ItemIds(Backend_.Of("claude.chat.s1.reset")
                             .first()
                             .value("items")
                             .toArray()),
                 "c0,c1");
    }

    void ASilentAdapterIsKilledAndTheQueueGoesOn() {
        // On initialize: killed, started again.
        WriteFile(Control("initialize.json"), "{\"mode\":\"hang\"}");
        // Long enough for two slow starts of the adapter in a row.
        QVERIFY(StartBackend({"--acp-timeout-ms", "3000"}));
        const qint64 id =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // The start has read the mode; starts.ndjson is written before that.
        QVERIFY(QTest::qWaitFor(
            [&] {
                for (const QJsonObject& read :
                     ReadLines(Control("initialize.ndjson"))) {
                    if (read.value("mode") == "hang") {
                        return true;
                    }
                }
                return false;
            },
            TIMEOUT_MS));
        WriteFile(Control("initialize.json"), "{\"mode\":\"ok\"}");
        const QJsonObject result =
            Backend_.Await(id).value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
        QVERIFY(Starts().size() >= 2);
    }

    void ASilentReadIsAProblemAndTheOtherSessionIsRead() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID1, QJsonArray{QJsonObject{{"hang", true}}});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend({"--acp-timeout-ms", "3000"}));
        const qint64 first =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        const qint64 second =
            Backend_.Send("claude.chat.open", Backend::Session("s2"));
        const QJsonObject silent =
            Backend_.Await(first).value("result").toObject();
        QCOMPARE(silent.value("status").toObject().value("problem").toString(),
                 "Claude ACP adapter did not answer in 3 s");
        const QJsonObject other =
            Backend_.Await(second).value("result").toObject();
        QCOMPARE(ItemIds(other.value("items").toArray()), "c0,c1");
    }

    void ANewSessionIdIsAReset() {
        Script(SID2, QJsonArray{Play("tool_call.updates.ndjson")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Agents({Entry("s1", "working", SID2)});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(ItemIds(Backend_.Of("claude.chat.s1.reset")
                             .first()
                             .value("items")
                             .toArray()),
                 "toolu-2");
        const QJsonObject read = AcpRequests("_session/read").last();
        QCOMPARE(read.value("params").toObject().value("sessionId").toString(),
                 SID2);
        QCOMPARE(read.value("params")
                     .toObject()
                     .value("replayFrom")
                     .toObject()
                     .value("type")
                     .toString(),
                 "start");
    }

    // With no process the listing names the first transcript of a session; the
    // one it went on in is `resumeSessionId` of its state.json. Both the poll
    // (the open) and the listing of a send take it.
    void AnEndedSessionIsReadFromItsResumedTranscript() {
        ResumedAs(SID2);
        Script(SID2, QJsonArray{Play("tool_call.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "toolu-2");
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        Touch(SID2);
        QTRY_COMPARE_WITH_TIMEOUT(ReadsOf(SID2), 2, TIMEOUT_MS);
        QCOMPARE(ReadsOf(SID1), 0);
        QVERIFY(Backend_.Of("claude.chat.s1.reset").isEmpty());
    }

    void AProcessThatEndsKeepsTheChatOnItsTranscript() {
        ResumedAs(SID2);
        QJsonObject running = Entry("s1", "working", SID2);
        running.insert("pid", 1);
        Agents({running});
        Script(SID2, QJsonArray{Play("tool_call.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        // The process has gone: the listing is back to the first id.
        Agents({Entry("s1", "done", SID1)});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 1),
                 qUtf8Printable(Backend_.Describe()));
        Touch(SID2);
        QTRY_COMPARE_WITH_TIMEOUT(ReadsOf(SID2), 2, TIMEOUT_MS);
        QCOMPARE(ReadsOf(SID1), 0);
        QVERIFY(Backend_.Of("claude.chat.s1.reset").isEmpty());
    }

    // A state.json read half written does not take an open chat back to the
    // first transcript.
    void ATornStateFileKeepsTheChatOnItsTranscript() {
        ResumedAs(SID2);
        Script(SID2, QJsonArray{Play("tool_call.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "toolu-2");
        WriteFile(Path("home/jobs/s1/state.json"), "{\"resumeSess");
        // The new state comes from a listing made after the write.
        Agents({Entry("s1", "failed", SID1)});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 1),
                 qUtf8Printable(Backend_.Describe()));
        Touch(SID2);
        QTRY_COMPARE_WITH_TIMEOUT(ReadsOf(SID2), 2, TIMEOUT_MS);
        QCOMPARE(ReadsOf(SID1), 0);
        QVERIFY(Backend_.Of("claude.chat.s1.reset").isEmpty());
    }

    void TheListingIdStaysWithNoUsableResumedId_data() {
        QTest::addColumn<QByteArray>("state");
        QTest::addColumn<bool>("running");
        // No raw strings: moc loses the class after one with a quote in it.
        const QByteArray resumed =
            "{\"resumeSessionId\":\"" + SID2.toLatin1() + "\"}";
        QTest::newRow("no file") << QByteArray() << false;
        QTest::newRow("not JSON") << QByteArray("{\"resumeSess") << false;
        QTest::newRow("no key") << QByteArray("{\"state\":\"done\"}") << false;
        QTest::newRow("no id")
            << QByteArray("{\"resumeSessionId\":\"../x\"}") << false;
        QTest::newRow("a process") << resumed << true;
    }
    void TheListingIdStaysWithNoUsableResumedId() {
        QFETCH(QByteArray, state);
        QFETCH(bool, running);
        if (!state.isEmpty()) {
            WriteFile(Path("home/jobs/s1/state.json"), state);
        }
        if (running) {
            QJsonObject entry = Entry("s1", "working", SID1);
            entry.insert("pid", 1);
            Agents({entry});
        }
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
    }

    // The wait of the listing is one `items` and one `status`, and the adapter
    // is not read.
    void AWaitInTheListingIsOneItemsEvent() {
        Script(SID1, QJsonArray{Play("tool_pending.updates.ndjson")});
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(result.value("items")
                     .toArray()
                     .at(1)
                     .toObject()
                     .value("status")
                     .toString(),
                 "pending");
        Agents({Entry("s1", "needs_input", SID1, "/work/p1", "permission")});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 1),
                 qUtf8Printable(Backend_.Describe()));
        const QJsonObject status = Backend_.Of("claude.chat.s1.status").first();
        QCOMPARE(status.value("state").toString(), "blocked");
        QCOMPARE(status.value("detail").toString(), "permission");
        QCOMPARE(Backend_.Of("claude.chat.s1.items").size(), 1);
        QCOMPARE(Backend_.Of("claude.chat.s1.items")
                     .first()
                     .value("items")
                     .toArray()
                     .at(0)
                     .toObject()
                     .value("status")
                     .toString(),
                 "waiting");
        QCOMPARE(Reads(), 1);
        // And back.
        Agents({Entry("s1", "working", SID1)});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 2),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(Backend_.Of("claude.chat.s1.items").size(), 2);
        QCOMPARE(Backend_.Of("claude.chat.s1.items")
                     .at(1)
                     .value("items")
                     .toArray()
                     .at(0)
                     .toObject()
                     .value("status")
                     .toString(),
                 "pending");
        QCOMPARE(Reads(), 1);
    }

    // The next read of a session is not sooner than the longer of 100 ms and
    // the last read, after its end.
    void TheNextReadWaitsForThePause() {
        Script(SID1,
               QJsonArray{Play("plain_turn.updates.ndjson"),
                          QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"delayMs", 700}},
                          Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY(WaitForReads(2));
        // During the read.
        Touch(SID1);
        // start, end, start, end, start: the third read has begun.
        QTRY_VERIFY_WITH_TIMEOUT(ReadLines(Control("times.ndjson")).size() >= 5,
                                 TIMEOUT_MS);
        const QList<QJsonObject> times = ReadLines(Control("times.ndjson"));
        const qint64 end = times.at(3).value("ms").toInteger();
        const qint64 start = times.at(4).value("ms").toInteger();
        QVERIFY2(start - end >= 650,
                 qUtf8Printable(QString::number(start - end)));
    }

    void CloseCountsOpensAndStopsTheReading() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID2);
        // No warm chats: this is the close of a chat that is kept nowhere.
        QVERIFY(StartBackend({"--max-warm-chats", "0"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        // Retry of a panel: close, then open. It does not grow the count.
        QVERIFY(Backend_.Open().contains("result"));
        // A close with no open is null and does nothing.
        QVERIFY(Backend_.Close().value("result").isNull());
        QVERIFY(Backend_.Close().value("result").isNull());
        QVERIFY(Backend_.Close().contains("result"));
        // The adapter that is the last one's goes with the last close.
        const qint64 pid = Starts().last().value("pid").toInteger();
        QVERIFY(QTest::qWaitFor(
            [&] { return ::kill(static_cast<pid_t>(pid), 0) != 0; },
            TIMEOUT_MS));
        // Not read after close. The read of the change of another chat that
        // comes after the change of this one is the barrier.
        QVERIFY(Backend_.Open("s2").contains("result"));
        const qsizetype closedReads = ReadsOf(SID1);
        const qsizetype barrierReads = ReadsOf(SID2);
        Touch(SID1);
        Touch(SID2);
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID2) > barrierReads, TIMEOUT_MS);
        QCOMPARE(ReadsOf(SID1), closedReads);
    }

    // How many reads of the session began at the start of its transcript.
    qsizetype StartReadsOf(const QString& sid) const {
        qsizetype count = 0;
        for (const QJsonObject& request : AcpRequests("_session/read")) {
            const QJsonObject params = request.value("params").toObject();
            count += params.value("sessionId") == sid &&
                     params.value("replayFrom")
                             .toObject()
                             .value("type")
                             .toString() == "start";
        }
        return count;
    }

    static bool Alive(qint64 pid) {
        return ::kill(static_cast<pid_t>(pid), 0) == 0;
    }

    // A chat closed to zero stays loaded: the open that follows is answered
    // from its list, the adapter is not started again and the transcript is
    // not read from its start; what changed is read by the cursor.
    void AClosedChatIsWarmAndReopensWithNoNewAdapterAndNoReadFromTheStart() {
        QVERIFY(StartBackend());
        const QJsonObject first = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(first.value("items").toArray()), "c0,c1");
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(Starts().size(), 1);
        QVERIFY(Alive(Starts().first().value("pid").toInteger()));
        const QJsonObject again = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,c1");
        // The catch-up is a read by the cursor; it comes after the answer.
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID1) >= 2, TIMEOUT_MS);
        QCOMPARE(Starts().size(), 1);
        QCOMPARE(StartReadsOf(SID1), 1);
        QCOMPARE(AcpRequests("_session/read")
                     .at(1)
                     .value("params")
                     .toObject()
                     .value("replayFrom")
                     .toObject()
                     .value("type")
                     .toString(),
                 "cursor");
    }

    // A warm chat has no client: a read that was going at the close lands in
    // its list and publishes nothing; the open that wakes it answers with it.
    void AWarmChatPublishesNothingUntilItIsOpenedAgain() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID1, QJsonArray{Play("tail.updates.ndjson", 0),
                                QJsonObject{{"file", "tail.updates.ndjson"},
                                            {"group", 1},
                                            {"gate", "go"}}});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        // The read stands at the gate.
        QVERIFY(WaitForReads(2));
        QVERIFY(Backend_.Close().contains("result"));
        const qsizetype events = Backend_.Of("claude.chat.s1.items").size() +
                                 Backend_.Of("claude.chat.s1.status").size();
        WriteFile(Control("go"), "");
        // The read of s2 goes after the one of s1 in the adapter: its answer
        // is the barrier.
        QVERIFY(Backend_.Open("s2").contains("result"));
        QCOMPARE(Backend_.Of("claude.chat.s1.items").size() +
                     Backend_.Of("claude.chat.s1.status").size(),
                 events);
        const QJsonObject again = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,toolu-2,c2");
        QCOMPARE(StartReadsOf(SID1), 1);
    }

    // The problem of a chat that went warm is not the problem of the next
    // open: the answer has none, and the catch-up read that fails again tells
    // it as a change.
    void AProblemOfAWarmChatIsToldAgainWhenItIsOpenedAgain() {
        const QJsonObject failure{
            {"error",
             QJsonObject{{"code", -32603},
                         {"message", "cannot read the transcript"},
                         {"data", QJsonObject{{"reason", "history_read_failed"},
                                              {"retryable", true}}}}}};
        Script(SID1,
               QJsonArray{Play("plain_turn.updates.ndjson"), failure, failure});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 1),
                 qUtf8Printable(Backend_.Describe()));
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(!Backend_.Open()
                     .value("result")
                     .toObject()
                     .value("status")
                     .toObject()
                     .contains("problem"));
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.status", 2),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(Backend_.Of("claude.chat.s1.status")
                     .at(1)
                     .value("problem")
                     .toString(),
                 "cannot read the transcript");
    }

    // A catch-up bigger than a page of events is read before the answer, by
    // the cursor, and goes in the answer only.
    void AWarmChatWhoseFileGrewALotIsCaughtUpBeforeTheAnswer() {
        Script(SID1, QJsonArray{Play("tail.updates.ndjson", 0),
                                Play("tail.updates.ndjson", 1)});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Touch(SID1, QString(300 * 1024, 'x') + "\n");
        const QJsonObject again = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,toolu-2,c2");
        QCOMPARE(StartReadsOf(SID1), 1);
        QCOMPARE(ReadsOf(SID1), 2);
        QCOMPARE(Starts().size(), 1);
        QVERIFY(Backend_.Of("claude.chat.s1.items").isEmpty());
        QVERIFY(Backend_.Of("claude.chat.s1.reset").isEmpty());
    }

    // The read that was going at the close may not have the growth: the answer
    // waits for the one after it.
    void AGrownWarmChatWaitsForTheReadAfterTheGoingOne() {
        Script(SID1, QJsonArray{Play("tail.updates.ndjson", 0),
                                QJsonObject{{"file", "tail.updates.ndjson"},
                                            {"group", 1},
                                            {"gate", "go"}},
                                QJsonObject{{"empty", true}}});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY(WaitForReads(2));
        QVERIFY(Backend_.Close().contains("result"));
        Touch(SID1, QString(300 * 1024, 'x') + "\n");
        const qint64 id =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // A refusal of the backend is the barrier: the open is taken.
        QVERIFY(Backend_.Open("nope").contains("error"));
        QVERIFY(!Backend_.Answered(id));
        WriteFile(Control("go"), "");
        const QJsonObject again = Backend_.Await(id).value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,toolu-2,c2");
        QCOMPARE(ReadsOf(SID1), 3);
    }

    // A close while the open waits for the catch-up: the list is still the old
    // one, so the next open waits for the read too.
    void AGrownWarmChatClosedBeforeItsReadWaitsForItAgain() {
        Script(SID1, QJsonArray{Play("tail.updates.ndjson", 0),
                                QJsonObject{{"file", "tail.updates.ndjson"},
                                            {"group", 1},
                                            {"gate", "go"}},
                                QJsonObject{{"empty", true}}});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Touch(SID1, QString(300 * 1024, 'x') + "\n");
        const qint64 first =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        QVERIFY(WaitForReads(2));
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(Backend_.Await(first).contains("result"));
        const qint64 second =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // A refusal of the backend is the barrier: the open is taken.
        QVERIFY(Backend_.Open("nope").contains("error"));
        QVERIFY(!Backend_.Answered(second));
        WriteFile(Control("go"), "");
        const QJsonObject again =
            Backend_.Await(second).value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,toolu-2,c2");
        QVERIFY(Backend_.Of("claude.chat.s1.items").isEmpty());
    }

    void AGrownWarmChatWhoseReadFailsAnswersWithTheProblem() {
        Script(SID1,
               QJsonArray{
                   Play("plain_turn.updates.ndjson"),
                   QJsonObject{
                       {"error",
                        QJsonObject{
                            {"code", -32603},
                            {"message", "cannot read the transcript"},
                            {"data", QJsonObject{{"reason",
                                                  "history_read_failed"}}}}}}});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Touch(SID1, QString(300 * 1024, 'x') + "\n");
        const QJsonObject again = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(again.value("items").toArray()), "c0,c1");
        QCOMPARE(again.value("status").toObject().value("problem").toString(),
                 "cannot read the transcript");
    }

    // `claude.chat.loaded` as the command answers it, and as the events said
    // it, oldest first: "s1,s2".
    static QString Joined(const QJsonObject& payload) {
        QStringList ids;
        for (const QJsonValue& id : payload.value("sessions").toArray()) {
            ids.append(id.toString());
        }
        return ids.join(u',');
    }
    QString LoadedNow() {
        return Joined(Backend_.Run("claude.chat.loaded", QJsonObject{})
                          .value("result")
                          .toObject());
    }
    QStringList LoadedEvents() const {
        QStringList sets;
        for (const QJsonObject& payload : Backend_.Of("claude.chat.loaded")) {
            sets.append(Joined(payload));
        }
        return sets;
    }

    void AChatIsLoadedFromItsFirstReadAndStaysWhenClosed() {
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "go"}}});
        QVERIFY(StartBackend());
        const qint64 open =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        // The read is sent and stands at the gate.
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(SID1) >= 1, TIMEOUT_MS);
        QCOMPARE(LoadedNow(), QString());
        QCOMPARE(LoadedEvents(), QStringList());
        WriteFile(Control("go"), "");
        QVERIFY(Backend_.Await(open).contains("result"));
        QCOMPARE(LoadedNow(), "s1");
        QCOMPARE(LoadedEvents(), QStringList{"s1"});
        // Closed and opened again, it stays: nothing is sent. The answer of
        // the command comes after what the close would have published.
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(LoadedNow(), "s1");
        QVERIFY(Backend_.Open().contains("result"));
        QCOMPARE(LoadedNow(), "s1");
        QCOMPARE(LoadedEvents(), QStringList{"s1"});
        QVERIFY(Backend_.Run("claude.chat.loaded", QJsonObject{{"a", 1}})
                    .contains("error"));
    }

    void ADroppedChatLeavesTheLoadedSet_data() {
        QTest::addColumn<QStringList>("flags");
        QTest::addColumn<QStringList>("sets");
        QTest::newRow("a newer one takes its place")
            << QStringList{"--max-warm-chats", "1"}
            << QStringList{"s1", "s1,s2", "s2"};
        QTest::newRow("not kept") << QStringList{"--max-warm-chats", "0"}
                                  << QStringList{"s1", "", "s2", ""};
    }

    void ADroppedChatLeavesTheLoadedSet() {
        QFETCH(QStringList, flags);
        QFETCH(QStringList, sets);
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend(flags));
        QVERIFY(Backend_.Open("s1").contains("result"));
        QVERIFY(Backend_.Close("s1").contains("result"));
        QVERIFY(Backend_.Open("s2").contains("result"));
        QVERIFY(Backend_.Close("s2").contains("result"));
        QCOMPARE(LoadedNow(), sets.last());
        QCOMPARE(LoadedEvents(), sets);
    }

    void AChatWhoseTimeIsOverLeavesTheLoadedSet() {
        QVERIFY(StartBackend({"--warm-chat-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(Backend_.WaitFor("claude.chat.loaded", 2));
        QCOMPARE(LoadedEvents(), (QStringList{"s1", ""}));
        QCOMPARE(LoadedNow(), QString());
    }

    void AChatOfARemovedSessionLeavesTheLoadedSet_data() {
        QTest::addColumn<bool>("closed");
        QTest::newRow("open") << false;
        QTest::newRow("closed") << true;
    }

    void AChatOfARemovedSessionLeavesTheLoadedSet() {
        QFETCH(bool, closed);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        if (closed) {
            QVERIFY(Backend_.Close().contains("result"));
        }
        Agents({});
        QVERIFY(Backend_.WaitFor("claude.chat.loaded", 2));
        QCOMPARE(LoadedEvents(), (QStringList{"s1", ""}));
        QCOMPARE(LoadedNow(), QString());
    }

    // `/clear` of a closed chat: the list of the old transcript is not kept.
    void AWarmChatOfAReplacedTranscriptIsDropped() {
        Script(SID2, QJsonArray{Play("tail.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Agents({Entry("s1", "working", SID2)});
        QVERIFY(Backend_.WaitFor("claude.chat.loaded", 2));
        QCOMPARE(LoadedEvents(), (QStringList{"s1", ""}));
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,toolu-2");
    }

    // At most MAX closed chats stay: the one closed first goes with its cursor.
    void TheOldestClosedChatGoesWhenTheLimitIsPassed() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID2);
        QVERIFY(StartBackend({"--max-warm-chats", "1"}));
        QVERIFY(Backend_.Open("s1").contains("result"));
        QVERIFY(Backend_.Close("s1").contains("result"));
        QVERIFY(Backend_.Open("s2").contains("result"));
        QVERIFY(Backend_.Close("s2").contains("result"));
        // s2 is warm and keeps the adapter, s1 went.
        QVERIFY(Backend_.Open("s2").contains("result"));
        QCOMPARE(StartReadsOf(SID2), 1);
        QVERIFY(Backend_.Close("s2").contains("result"));
        QVERIFY(Backend_.Open("s1").contains("result"));
        QCOMPARE(StartReadsOf(SID1), 2);
        QCOMPARE(Starts().size(), 1);
    }

    // A warm chat that nobody opens goes after its time; with none left the
    // adapter stops. The time is the flag of the backend; the test waits for
    // the stop, not for a time.
    void AnExpiredWarmChatIsDroppedAndTheLastOneStopsTheAdapter() {
        QVERIFY(StartBackend({"--warm-chat-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        const qint64 pid = Starts().last().value("pid").toInteger();
        QVERIFY(QTest::qWaitFor([&] { return !Alive(pid); }, TIMEOUT_MS));
        QVERIFY(Backend_.Open().contains("result"));
        QCOMPARE(Starts().size(), 2);
        QCOMPARE(StartReadsOf(SID1), 2);
    }

    // A close that comes while the open still waits for the first listing
    // follows it: no chat stays open, no adapter goes on.
    void ACloseRightAfterAnOpenClosesIt() {
        WriteFile(Path("agents.hold"), "");
        QVERIFY(StartBackend());
        const qint64 open =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        const qint64 close =
            Backend_.Send("claude.chat.close", Backend::Session("s1"));
        // The listing is held: neither can have been answered.
        QVERIFY(QTest::qWaitFor([&] { return AgentsRuns() >= 1; }, TIMEOUT_MS));
        QVERIFY(!Backend_.Answered(open) && !Backend_.Answered(close));
        QVERIFY(QFile::remove(Path("agents.hold")));
        QVERIFY(Backend_.Await(open).contains("result"));
        QVERIFY(Backend_.Await(close).contains("result"));
        // An adapter that was started for the open went with the close.
        for (const QJsonObject& start : Starts()) {
            const qint64 pid = start.value("pid").toInteger();
            QVERIFY(QTest::qWaitFor(
                [&] { return ::kill(static_cast<pid_t>(pid), 0) != 0; },
                TIMEOUT_MS));
        }
    }

    // The first open of two got its empty answer before there was anything to
    // read; the one that waits gets the list, and the first one the event.
    void TheFirstReadIsAResetForAnOpenThatWasAnswered() {
        Agents({Entry("s1", "working", "")});
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "go"}}});
        QVERIFY(StartBackend());
        const QJsonObject answered = Backend_.Open();
        QVERIFY(answered.value("result")
                    .toObject()
                    .value("items")
                    .toArray()
                    .isEmpty());
        // The session gets its transcript; the read starts and stands at the
        // gate.
        Agents({Entry("s1", "working", SID1)});
        QVERIFY(WaitForReads(1));
        const qint64 waiting =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        WriteFile(Control("go"), "");
        const QJsonObject result =
            Backend_.Await(waiting).value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
    }

    // A session that loses its sessionId has nothing to wait for.
    void AnOpenThatWaitsIsAnsweredWhenTheSessionIdGoes() {
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "go"}}});
        QVERIFY(StartBackend());
        const qint64 open =
            Backend_.Send("claude.chat.open", Backend::Session("s1"));
        QVERIFY(WaitForReads(1));
        QVERIFY(!Backend_.Answered(open));
        Agents({Entry("s1", "working", "")});
        const QJsonObject result =
            Backend_.Await(open).value("result").toObject();
        QVERIFY2(result.contains("items"),
                 QJsonDocument(result).toJson().constData());
        QVERIFY(result.value("items").toArray().isEmpty());
        WriteFile(Control("go"), "");
    }

    void HistoryAndTheLimitsOfAPage() {
        // 450 items; then the same list whose first one is another.
        const auto stream = [this](const QString& name, int count,
                                   const QString& first) {
            QByteArray text;
            for (int i = 0; i < count; ++i) {
                const QString body = i == 0 ? first : QString("m%1").arg(i);
                text +=
                    QJsonDocument(
                        QJsonObject{
                            {"jsonrpc", "2.0"},
                            {"method", "session/update"},
                            {"params",
                             QJsonObject{
                                 {"sessionId", SID1},
                                 {"update",
                                  QJsonObject{
                                      {"sessionUpdate", "agent_message_chunk"},
                                      {"content",
                                       QJsonObject{{"type", "text"},
                                                   {"text", body}}}}}}}})
                        .toJson(QJsonDocument::Compact) +
                    '\n';
            }
            text +=
                "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"cursorId\":"
                "\"c\"}}\n";
            WriteFile(Path(name), text);
        };
        stream("first.ndjson", 450, "m0");
        stream("second.ndjson", 451, "other");
        Script(SID1, QJsonArray{QJsonObject{{"file", Path("first.ndjson")}},
                                QJsonObject{{"invalidCursor", true}},
                                QJsonObject{{"file", Path("second.ndjson")}}});
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        const QJsonArray items = result.value("items").toArray();
        QCOMPARE(items.size(), 200);
        QCOMPARE(items.first().toObject().value("seq").toInteger(), 250);
        QCOMPARE(result.value("more").toBool(), true);
        // The pages of history.
        const auto history = [&](qint64 before, const QJsonValue& limit) {
            QJsonObject args{{"session", "s1"}, {"before", before}};
            if (!limit.isUndefined()) {
                args.insert("limit", limit);
            }
            return Backend_.Run("claude.chat.history", args);
        };
        QJsonObject page = history(250, 100).value("result").toObject();
        QCOMPARE(page.value("items").toArray().size(), 100);
        QCOMPARE(page.value("items")
                     .toArray()
                     .first()
                     .toObject()
                     .value("seq")
                     .toInteger(),
                 150);
        QCOMPARE(page.value("items")
                     .toArray()
                     .last()
                     .toObject()
                     .value("seq")
                     .toInteger(),
                 249);
        QCOMPARE(page.value("more").toBool(), true);
        page = history(250, QJsonValue::Undefined).value("result").toObject();
        QCOMPARE(page.value("items").toArray().size(), 200);
        QCOMPARE(page.value("more").toBool(), true);
        page = history(50, QJsonValue::Undefined).value("result").toObject();
        QCOMPARE(page.value("items").toArray().size(), 50);
        QCOMPARE(page.value("more").toBool(), false);
        QCOMPARE(history(50, 0).value("error").toObject().value("code").toInt(),
                 -32602);
        QCOMPARE(
            history(50, 201).value("error").toObject().value("code").toInt(),
            -32602);
        // A reset over 200 items is cut, with `more`.
        Touch(SID1);
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
        const QJsonObject reset = Backend_.Of("claude.chat.s1.reset").first();
        QCOMPARE(reset.value("items").toArray().size(), 200);
        QCOMPARE(reset.value("more").toBool(), true);
    }

    void HiddenPlanSlotsDoNotCountTowardAPage() {
        // 3 messages (seq 0-2), 8 plan updates: seq 3-9 are replaced slots with
        // no entries, seq 10 is the plan shown.
        QByteArray text;
        const auto line = [&](const QJsonObject& update) {
            text +=
                QJsonDocument(
                    QJsonObject{{"jsonrpc", "2.0"},
                                {"method", "session/update"},
                                {"params", QJsonObject{{"sessionId", SID1},
                                                       {"update", update}}}})
                    .toJson(QJsonDocument::Compact) +
                '\n';
        };
        for (int i = 0; i < 3; ++i) {
            line({{"sessionUpdate", "agent_message_chunk"},
                  {"content", QJsonObject{{"type", "text"},
                                          {"text", QString("m%1").arg(i)}}}});
        }
        for (int i = 0; i < 8; ++i) {
            line({{"sessionUpdate", "plan"},
                  {"entries",
                   QJsonArray{QJsonObject{{"content", QString("p%1").arg(i)},
                                          {"status", "pending"}}}}});
        }
        text +=
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"cursorId\":\"c\"}}\n";
        WriteFile(Path("plans.ndjson"), text);
        Script(SID1, QJsonArray{QJsonObject{{"file", Path("plans.ndjson")}}});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        const QJsonObject page =
            Backend_
                .Run("claude.chat.history",
                     QJsonObject{
                         {"session", "s1"}, {"before", 10}, {"limit", 2}})
                .value("result")
                .toObject();
        int shown = 0;
        for (const QJsonValue& value : page.value("items").toArray()) {
            const QJsonObject item = value.toObject();
            shown += item.value("kind").toString() != "plan" ||
                     !item.value("entries").toArray().isEmpty();
        }
        QCOMPARE(shown, 2);
        QCOMPARE(page.value("items").toArray().first().toObject().value("seq"),
                 1);
        QCOMPARE(page.value("more").toBool(), true);
    }

    void ABatchOverFourMebibytesIsCut() {
        // 20 messages of 250 000 characters, read by the cursor.
        QByteArray text;
        for (int i = 0; i < 20; ++i) {
            text +=
                QJsonDocument(
                    QJsonObject{
                        {"jsonrpc", "2.0"},
                        {"method", "session/update"},
                        {"params",
                         QJsonObject{
                             {"sessionId", SID1},
                             {"update",
                              QJsonObject{
                                  {"sessionUpdate", "agent_message_chunk"},
                                  {"content",
                                   QJsonObject{
                                       {"type", "text"},
                                       {"text", QString(250'000,
                                                        QChar('a' + i))}}}}}}}})
                    .toJson(QJsonDocument::Compact) +
                '\n';
        }
        text +=
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"cursorId\":\"c\"}}\n";
        WriteFile(Path("huge.ndjson"), text);
        Script(SID1, QJsonArray{Play("plain_turn.updates.ndjson"),
                                QJsonObject{{"file", Path("huge.ndjson")}}});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1);
        QVERIFY(QTest::qWaitFor(
            [&] {
                qsizetype items = 0;
                for (const QJsonObject& event :
                     Backend_.Of("claude.chat.s1.items")) {
                    items += event.value("items").toArray().size();
                }
                return items >= 20;
            },
            TIMEOUT_MS));
        const QList<QJsonObject> events = Backend_.Of("claude.chat.s1.items");
        QVERIFY(events.size() >= 2);
        qint64 last = 1;
        for (const QJsonObject& event : events) {
            QVERIFY(QJsonDocument(event.value("items").toArray())
                        .toJson(QJsonDocument::Compact)
                        .size() <= 4 * 1024 * 1024);
            for (const QJsonValue& item : event.value("items").toArray()) {
                QCOMPARE(item.toObject().value("seq").toInteger(), last + 1);
                last = item.toObject().value("seq").toInteger();
            }
        }
    }

    // The records of Claude Code 2.1.355 for `/model` or `/effort` with an
    // argument, made anonymous: the caveat, the command and its output.
    static QByteArray Reply(const QString& said,
                            const QString& command = "model") {
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto record = [](const QString& parent, const QString& uuid,
                               const QString& content) {
            return QJsonDocument(
                       QJsonObject{
                           {"parentUuid", parent},
                           {"isSidechain", false},
                           {"type", "user"},
                           {"message", QJsonObject{{"role", "user"},
                                                   {"content", content}}},
                           {"uuid", uuid},
                           {"rowSource", "local"}})
                       .toJson(QJsonDocument::Compact) +
                   '\n';
        };
        return record("A0", id + "-1",
                      "<local-command-caveat>…</local-command-caveat>") +
               record(id + "-1", id + "-2",
                      QString("<command-name>/%1</command-name>\n            "
                              "<command-message>%1</command-message>\n"
                              "            <command-args>x</command-args>")
                          .arg(command)) +
               record(
                   id + "-2", id + "-3",
                   "<local-command-stdout>" + said + "</local-command-stdout>");
    }
    // The pair that the menu of `/model` writes (Claude Code 2.1.325).
    static QByteArray MenuReply(const QString& said) {
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto record = [](const QString& parent, const QString& uuid,
                               const QString& content) {
            return QJsonDocument(QJsonObject{{"parentUuid", parent},
                                             {"isSidechain", false},
                                             {"type", "system"},
                                             {"subtype", "local_command"},
                                             {"content", content},
                                             {"uuid", uuid}})
                       .toJson(QJsonDocument::Compact) +
                   '\n';
        };
        return record("A0", id + "-1",
                      "<command-name>/model</command-name>\n            "
                      "<command-message>model</command-message>\n"
                      "            <command-args></command-args>") +
               record(
                   id + "-1", id + "-2",
                   "<local-command-stdout>" + said + "</local-command-stdout>");
    }
    static QByteArray SetModel() {
        return Reply(
            "Set model to `Sonnet 5.6` and saved as your default for new "
            "sessions");
    }
    static QByteArray SetMedium() {
        return Reply(
            "Set effort level to medium (saved as your default for new "
            "sessions): Balanced approach with standard implementation and "
            "testing",
            "effort");
    }

    // The `switching` of the last status of s1.
    QJsonObject Switching() const {
        const QList<QJsonObject> events = Backend_.Of("claude.chat.s1.status");
        return events.isEmpty() ? QJsonObject{}
                                : events.last().value("switching").toObject();
    }
    QJsonValue LastStatusValue(const QString& key) const {
        const QList<QJsonObject> events = Backend_.Of("claude.chat.s1.status");
        return events.isEmpty() ? QJsonValue() : events.last().value(key);
    }

    static QJsonObject Idle() {
        return Entry("s1", "working", SID1, "/work/p1", {}, "idle");
    }
    static QJsonObject Waiting(const QString& waitingFor) {
        return Entry("s1", "working", SID1, "/work/p1", waitingFor, "waiting");
    }
    // The answer of the question, as roostd writes it only while the question
    // is on the screen (recorded from Claude Code 2.1.355).
    static QJsonObject EnterOnTheQuestion() {
        return {{"agent", "claude"},
                {"session", "s1"},
                {"whenShown", QJsonObject{{"text", "❯ 1. Yes, switch to"},
                                          {"keys", QJsonArray{"Enter"}}}}};
    }
    static QJsonObject NotShown() {
        return {{"code", -32603},
                {"message", "the text is not on the screen"},
                {"data", QJsonObject{{"notShown", true}}}};
    }
    QJsonObject SetSonnet() {
        return Backend_.Run(
            "claude.chat.setModel",
            QJsonObject{{"session", "s1"}, {"model", "sonnet"}});
    }
    // An idle session with its chat open.
    bool OpenIdle(const QStringList& flags = {}) {
        Agents({Idle()});
        return StartBackend(flags) && Backend_.Open().contains("result");
    }
    // A chat whose read never ends: nothing but a listing reads its file. The
    // second run of `claude agents` begins after the first is applied.
    bool OpenUnloaded() {
        Script(SID1,
               QJsonArray{QJsonObject{{"file", "plain_turn.updates.ndjson"},
                                      {"group", 0},
                                      {"gate", "never"}}});
        Agents({Idle()});
        if (!StartBackend()) {
            return false;
        }
        Backend_.Send("claude.chat.open", Backend::Session("s1"));
        return QTest::qWaitFor([&] { return AgentsRuns() >= 2; }, TIMEOUT_MS);
    }
    // Some listings that began from now are applied.
    bool Listings() {
        const qsizetype runs = AgentsRuns();
        return QTest::qWaitFor([&] { return AgentsRuns() >= runs + 3; },
                               TIMEOUT_MS);
    }

    void AModelChangesWithNoQuestion() {
        QVERIFY(OpenIdle());
        const QJsonObject set = SetSonnet();
        QVERIFY2(set.contains("result"),
                 QJsonDocument(set).toJson().constData());
        QCOMPARE(Backend_.Sends.size(), 1);
        QCOMPARE(Backend_.Sends.at(0),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"paste", "/model sonnet"},
                              {"keys", QJsonArray{"Enter"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            Switching(),
            (QJsonObject{
                {"kind", "model"}, {"to", "sonnet"}, {"state", "pending"}}),
            TIMEOUT_MS);
        // The output of another command ends nothing; the mode of the record
        // after it is the barrier.
        AppendTo(Transcript(Dir_->path(), SID1),
                 Reply("Set model to `Haiku 5.5`", "other") +
                     "{\"type\":\"permission-mode\",\"permissionMode\":"
                     "\"plan\"}\n");
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusValue("mode").toString(), "plan",
                                  TIMEOUT_MS);
        QCOMPARE(Switching().value("state").toString(), "pending");
        AppendTo(Transcript(Dir_->path(), SID1), SetModel());
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
        QCOMPARE(LastStatusValue("modelName").toString(), "Sonnet 5.6");
        // The record has no id of the model.
        QVERIFY(LastStatusValue("model").isUndefined());
        QCOMPARE(Backend_.Sends.size(), 1);
    }

    void TheQuestionOfAModelChangeGetsOneEnter() {
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
        // Listings that still show the question bring no second one; the
        // status of the idle session is after all of them.
        QVERIFY(Listings());
        QCOMPARE(Switching().value("state").toString(), "pending");
        Agents({Idle()});
        QTRY_VERIFY_WITH_TIMEOUT(LastStatusValue("detail").isUndefined(),
                                 TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.size(), 2);
        AppendTo(Transcript(Dir_->path(), SID1), SetModel());
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
    }

    void AnotherPromptGetsNoEnter_data() {
        QTest::addColumn<QString>("waitingFor");
        QTest::addColumn<QString>("text");
        QTest::newRow("permission prompt")
            << "permission prompt"
            << "Claude asks for permission in the terminal";
        QTest::newRow("input needed")
            << "input needed" << "Claude asks a question in the terminal";
        QTest::newRow("another dialog")
            << "sandbox request" << "A dialog is open in the terminal";
        QTest::newRow("no name") << "" << "A dialog is open in the terminal";
    }
    // Then the question: its Enter is refused while the screen does not show
    // it, one request at a time, and is written once.
    void AnotherPromptGetsNoEnter() {
        QFETCH(QString, waitingFor);
        QFETCH(QString, text);
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        Agents({Waiting(waitingFor)});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "waiting", TIMEOUT_MS);
        QCOMPARE(Switching().value("text").toString(), text);
        QVERIFY(Listings());
        Agents({Idle()});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "pending", TIMEOUT_MS);
        QVERIFY(!Switching().contains("text"));
        QCOMPARE(Backend_.Sends.size(), 1);

        Backend_.HoldSends = true;
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        QVERIFY(Listings());
        QCOMPARE(Backend_.Sends.size(), 2);
        Backend_.Fail(Backend_.HeldSends.takeFirst(), NotShown());
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "waiting", TIMEOUT_MS);
        // The next listing tries again.
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 3, TIMEOUT_MS);
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "pending", TIMEOUT_MS);
        QVERIFY(Listings());
        QCOMPARE(Backend_.Sends.size(), 3);
        QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
        QCOMPARE(Backend_.Sends.at(2), EnterOnTheQuestion());
    }

    // An old roostd knows no `whenShown` and refuses the request.
    void AnotherErrorOfTheEnterFails_data() {
        QTest::addColumn<int>("code");
        QTest::newRow("the terminal is gone") << -32603;
        QTest::newRow("an old roostd") << -32602;
    }
    void AnotherErrorOfTheEnterFails() {
        QFETCH(int, code);
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        Backend_.SendError = {{"code", code}, {"message", "terminal gone"}};
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "failed", TIMEOUT_MS);
        QCOMPARE(Switching().value("text").toString(),
                 "roostd could not confirm the change (terminal gone); answer "
                 "in the terminal");
        QVERIFY(Listings());
        QCOMPARE(Backend_.Sends.size(), 2);
    }

    // Another choice while the question is open is refused, and the switch
    // that waits goes on.
    void AChoiceWhileASwitchWaitsLeavesItAlone() {
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        Agents({Waiting("permission prompt")});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "waiting", TIMEOUT_MS);
        for (const bool effort : {false, true}) {
            QVERIFY(Backend_
                        .Run(effort ? "claude.chat.setEffort"
                                    : "claude.chat.setModel",
                             QJsonObject{{"session", "s1"},
                                         {effort ? "effort" : "model", "high"}})
                        .contains("error"));
        }
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
        QCOMPARE(Switching().value("to").toString(), "sonnet");
    }

    // The text follows the dialog, and the limit runs again when there is
    // none.
    void AWaitingSwitchFollowsTheDialogs() {
        // The first listing after the send stops the limit.
        QVERIFY(OpenIdle({"--switch-limit-ms", QString::number(TIMEOUT_MS)}));
        Backend_.HoldSends = true;
        const qint64 id =
            Backend_.Send("claude.chat.setModel",
                          QJsonObject{{"session", "s1"}, {"model", "sonnet"}});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        Agents({Waiting("sandbox request")});
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        QVERIFY(!Backend_.Await(id).contains("timeout"));
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("text").toString(),
                                  "A dialog is open in the terminal",
                                  TIMEOUT_MS);
        Agents({Waiting("input needed")});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("text").toString(),
                                  "Claude asks a question in the terminal",
                                  TIMEOUT_MS);
        Agents({Idle()});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("text").toString(),
                                  "Claude Code has not answered; check the "
                                  "terminal",
                                  2 * TIMEOUT_MS);
    }

    // The adapter has not read the file (held, or a line over the limit): the
    // listing reads the answer itself.
    void TheAnswerIsReadWithNoReadOfTheAdapter_data() {
        QTest::addColumn<bool>("tooLarge");
        QTest::newRow("the read is held") << false;
        QTest::newRow("a line over the limit") << true;
    }
    void TheAnswerIsReadWithNoReadOfTheAdapter() {
        QFETCH(bool, tooLarge);
        if (tooLarge) {
            Script(SID1, QJsonArray{QJsonObject{{"giant", true}}});
            QVERIFY(OpenIdle());
        } else {
            QVERIFY(OpenUnloaded());
        }
        QVERIFY(SetSonnet().contains("result"));
        AppendTo(Transcript(Dir_->path(), SID1), SetModel());
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.chat.s1.status").isEmpty() &&
                Switching().isEmpty(),
            TIMEOUT_MS);
        QCOMPARE(LastStatusValue("modelName").toString(), "Sonnet 5.6");
    }

    // The limit runs out with the answer in the file and no listing to read
    // it.
    void TheLimitReadsTheAnswerFirst() {
        Script(SID1, QJsonArray{QJsonObject{{"giant", true}}});
        QVERIFY(OpenIdle({"--switch-limit-ms", "1"}));
        Backend_.HoldSends = true;
        const qint64 id =
            Backend_.Send("claude.chat.setModel",
                          QJsonObject{{"session", "s1"}, {"model", "sonnet"}});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        // A listing goes and is held, and so is any other.
        WriteFile(Path("agents.hold.once"), "");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Path("agents.held")),
                                 TIMEOUT_MS);
        WriteFile(Path("agents.hold"), "");
        AppendTo(Transcript(Dir_->path(), SID1), SetModel());
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusValue("modelName").toString(),
                                  "Sonnet 5.6", TIMEOUT_MS);
        QVERIFY(Switching().isEmpty());
        QVERIFY(QFile::remove(Path("agents.hold")));
        QVERIFY(QFile::remove(Path("agents.held")));
        QVERIFY(Backend_.Await(id).contains("result"));
    }

    // Closed before its list is in, the chat stays for the question.
    void AnUnloadedChatKeepsItsSwitchWhenClosed() {
        QVERIFY(OpenUnloaded());
        QVERIFY(SetSonnet().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
    }

    // Without back quotes the end of the name is not known.
    void AModelNameWithNoQuotesIsNotGuessed() {
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "pending", TIMEOUT_MS);
        AppendTo(Transcript(Dir_->path(), SID1),
                 Reply("Set model to Sonnet 5.6 and saved as your default for "
                       "new sessions"));
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
        QVERIFY(LastStatusValue("modelName").isUndefined());
    }

    void AModelIsNotChangedWhileTheSessionWorksOrAsks_data() {
        QTest::addColumn<QString>("waitingFor");
        QTest::newRow("working") << "";
        QTest::newRow("dialog open") << "dialog open";
        QTest::newRow("permission prompt") << "permission prompt";
    }
    void AModelIsNotChangedWhileTheSessionWorksOrAsks() {
        QFETCH(QString, waitingFor);
        QVERIFY(OpenIdle());
        Agents({waitingFor.isEmpty()
                    ? Entry("s1", "working", SID1, "/work/p1", {}, "busy")
                    : Waiting(waitingFor)});
        const QJsonObject refused = SetSonnet();
        QVERIFY2(!refused.value("error")
                      .toObject()
                      .value("message")
                      .toString()
                      .isEmpty(),
                 QJsonDocument(refused).toJson().constData());
        QVERIFY(Backend_.Sends.isEmpty());
        QVERIFY(Switching().isEmpty());
    }

    // Any other output of the command is a failure with its own words. The
    // texts of the effort rows are from the binary of Claude Code, not from a
    // record.
    void AnOutputOfNoChangeFails_data() {
        QTest::addColumn<bool>("effort");
        QTest::addColumn<QByteArray>("records");
        QTest::addColumn<QString>("text");
        QTest::newRow("kept the model, from the menu")
            << false << MenuReply("Kept model as `Opus 5.5`")
            << "Kept model as `Opus 5.5`";
        QTest::newRow("the variable stands")
            << true
            << Reply("Not applied: CLAUDE_CODE_EFFORT_LEVEL=low overrides it",
                     "effort")
            << "Not applied: CLAUDE_CODE_EFFORT_LEVEL=low overrides it";
        QTest::newRow("escapes and a long text")
            << true
            << Reply("\x1b[1mCouldn't set effort level:\x1b[22m\n" +
                         QString(400, u'x'),
                     "effort")
            << "Couldn't set effort level: " + QString(172, u'x') +
                   QChar(0x2026);
    }
    void AnOutputOfNoChangeFails() {
        QFETCH(bool, effort);
        QFETCH(QByteArray, records);
        QFETCH(QString, text);
        QVERIFY(OpenIdle());
        QVERIFY(
            Backend_
                .Run(effort ? "claude.chat.setEffort" : "claude.chat.setModel",
                     QJsonObject{{"session", "s1"},
                                 {effort ? "effort" : "model", "high"}})
                .contains("result"));
        AppendTo(Transcript(Dir_->path(), SID1), records);
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "failed", TIMEOUT_MS);
        QCOMPARE(Switching().value("text").toString(), text);
        QVERIFY(LastStatusValue("modelName").isUndefined());
        QVERIFY(LastStatusValue("effort").isUndefined());
    }

    // A choice of what the session has already.
    void KeptAsAskedIsNoFailure_data() {
        QTest::addColumn<QString>("to");
        QTest::addColumn<bool>("failed");
        QTest::newRow("the model asked for") << "opus" << false;
        QTest::newRow("another model") << "sonnet" << true;
        // A part of a word is not the name.
        QTest::newRow("a part of the name") << "pus" << true;
    }
    void KeptAsAskedIsNoFailure() {
        QFETCH(QString, to);
        QFETCH(bool, failed);
        QVERIFY(OpenIdle());
        QVERIFY(Backend_
                    .Run("claude.chat.setModel",
                         QJsonObject{{"session", "s1"}, {"model", to}})
                    .contains("result"));
        AppendTo(Transcript(Dir_->path(), SID1),
                 MenuReply("Kept model as `Opus 5.5`"));
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  failed ? "failed" : "", TIMEOUT_MS);
    }

    // `auto` is shown until an answer says which level it gave.
    void AnAutoEffortIsShownUntilAnAnswerNamesALevel() {
        QVERIFY(OpenIdle());
        const auto set = [this](const QString& effort) {
            return Backend_
                .Run("claude.chat.setEffort",
                     QJsonObject{{"session", "s1"}, {"effort", effort}})
                .contains("result");
        };
        QVERIFY(set("medium"));
        AppendTo(Transcript(Dir_->path(), SID1), SetMedium());
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
        QVERIFY(set("auto"));
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("to").toString(), "auto",
                                  TIMEOUT_MS);
        AppendTo(Transcript(Dir_->path(), SID1),
                 Reply("Effort level set to auto", "effort"));
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
        QCOMPARE(LastStatusValue("effort").toString(), "auto");
        AppendTo(Transcript(Dir_->path(), SID1),
                 Answer(",\"effort\":\"high\"").toUtf8());
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusValue("effort").toString(), "high",
                                  TIMEOUT_MS);
    }

    // The chat goes warm with the question not answered: the switch goes on.
    void ASwitchGoesOnWithTheChatClosed_data() {
        QTest::addColumn<QString>("waitingFor");
        QTest::addColumn<int>("sends");
        QTest::newRow("the question") << "dialog open" << 2;
        QTest::newRow("permission prompt") << "permission prompt" << 1;
    }
    void ASwitchGoesOnWithTheChatClosed() {
        QFETCH(QString, waitingFor);
        QFETCH(int, sends);
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Agents({Waiting(waitingFor)});
        QVERIFY(Listings());
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), sends, TIMEOUT_MS);
        if (sends == 2) {
            QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
        }
        const auto reopened = [this] {
            return Backend_.Open()
                .value("result")
                .toObject()
                .value("status")
                .toObject()
                .value("switching")
                .toObject();
        };
        QCOMPARE(reopened().value("state").toString(),
                 sends == 2 ? "pending" : "waiting");
        QVERIFY(Backend_.Close().contains("result"));
        // The answer of Claude Code is read with the chat closed.
        Agents({Idle()});
        AppendTo(Transcript(Dir_->path(), SID1), SetModel());
        QVERIFY(Listings());
        QVERIFY(reopened().isEmpty());
        QCOMPARE(Backend_.Sends.size(), sends);
    }

    // The close comes before the listing of the send has ended.
    void ACloseBeforeTheCommandIsWrittenDoesNotDropIt() {
        QVERIFY(OpenIdle());
        const qint64 id =
            Backend_.Send("claude.chat.setModel",
                          QJsonObject{{"session", "s1"}, {"model", "sonnet"}});
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(Backend_.Await(id).contains("result"));
        QCOMPARE(Backend_.Sends.size(), 1);
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.at(1), EnterOnTheQuestion());
    }

    // A session that ends takes its switch with it.
    void ASwitchOfAnEndedSessionIsForgotten() {
        QVERIFY(OpenIdle());
        QVERIFY(SetSonnet().contains("result"));
        QVERIFY(Backend_.Close().contains("result"));
        Agents({});
        QVERIFY(Listings());
        Agents({Waiting("dialog open")});
        QVERIFY(Listings());
        QCOMPARE(Backend_.Sends.size(), 1);
        QVERIFY(!Backend_.Open()
                     .value("result")
                     .toObject()
                     .value("status")
                     .toObject()
                     .contains("switching"));
    }

    // Also during a turn; `/effort` asks nothing, so no dialog gets an Enter.
    void AnEffortChanges() {
        QVERIFY(OpenIdle());
        Agents({Entry("s1", "working", SID1, "/work/p1", {}, "busy")});
        const QJsonObject set =
            Backend_.Run("claude.chat.setEffort",
                         QJsonObject{{"session", "s1"}, {"effort", "medium"}});
        QVERIFY2(set.contains("result"),
                 QJsonDocument(set).toJson().constData());
        QCOMPARE(Backend_.Sends.size(), 1);
        QCOMPARE(Backend_.Sends.at(0).value("paste").toString(),
                 "/effort medium");
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "waiting", TIMEOUT_MS);
        QCOMPARE(Switching().value("kind").toString(), "effort");
        QCOMPARE(Backend_.Sends.size(), 1);
        AppendTo(Transcript(Dir_->path(), SID1), SetMedium());
        QTRY_VERIFY_WITH_TIMEOUT(Switching().isEmpty(), TIMEOUT_MS);
        QCOMPARE(LastStatusValue("effort").toString(), "medium");
    }

    void AChangeWithNoAnswerFailsAtTheLimit() {
        QVERIFY(OpenIdle({"--switch-limit-ms", "1"}));
        QVERIFY(SetSonnet().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Switching().value("state").toString(),
                                  "failed", TIMEOUT_MS);
        QCOMPARE(Switching().value("text").toString(),
                 "Claude Code has not answered; check the terminal");
        // Nor an Enter for a question that shows after it.
        Agents({Waiting("dialog open")});
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusValue("detail").toString(),
                                  "dialog open", TIMEOUT_MS);
        QCOMPARE(Backend_.Sends.size(), 1);
    }

    // The three records of `/context`, from the fixture of the real adapter.
    static QByteArray ContextRecords() {
        QFile fixture(QStringLiteral(FIXTURES_DIR) +
                      "/claude_acp/context_real.jsonl");
        if (!fixture.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray records;
        const QList<QByteArray> lines = fixture.readAll().split('\n');
        for (qsizetype at = 2; at < 5 && at < lines.size(); ++at) {
            records += lines[at] + '\n';
        }
        return records;
    }
    // The `categories` of the last status of s1.
    QJsonObject Categories() const {
        return LastStatusValue("categories").toObject();
    }
    QJsonObject ReadContext() {
        return Backend_.Run("claude.chat.readContext", Backend::Session("s1"));
    }
    static QJsonObject StateOnly(const char* state) {
        return {{"state", state}};
    }

    void TheCategoriesAreReadOnlyWhenAsked() {
        QVERIFY(OpenIdle());
        QVERIFY(Listings());
        // The listings are the barrier: nothing was typed by itself.
        QVERIFY(Backend_.Sends.isEmpty());
        const QJsonObject read = ReadContext();
        QVERIFY2(read.contains("result"),
                 QJsonDocument(read).toJson().constData());
        QCOMPARE(Backend_.Sends.size(), 1);
        QCOMPARE(Backend_.Sends.at(0),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"paste", "/context"},
                              {"keys", QJsonArray{"Enter"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Categories(), StateOnly("pending"),
                                  TIMEOUT_MS);
        QVERIFY(Switching().isEmpty());
        // A second one while the first waits is refused.
        QVERIFY(ReadContext().contains("error"));
        AppendTo(Transcript(Dir_->path(), SID1), ContextRecords());
        QTRY_COMPARE_WITH_TIMEOUT(Categories().value("state").toString(),
                                  "idle", TIMEOUT_MS);
        const QJsonArray rows = Categories().value("rows").toArray();
        QCOMPARE(rows.size(), 6);
        QCOMPARE(rows.first().toObject(),
                 (QJsonObject{{"name", "System prompt"}, {"tokens", "2.7k"}}));
        QVERIFY(Categories().value("at").toInteger() > 0);
        QCOMPARE(Categories().value("count").toInt(), 1);
        QVERIFY(!LastStatusValue("queued").isArray());
        QCOMPARE(Backend_.Sends.size(), 1);
        AppendTo(Transcript(Dir_->path(), SID1),
                 R"({"type":"system","subtype":"compact_boundary"})"
                 "\n");
        QTRY_COMPARE_WITH_TIMEOUT(Categories(), StateOnly("idle"), TIMEOUT_MS);
    }

    // Typed in the terminal by the person: the same records, and no send.
    void TheCategoriesOfATypedContextShow() {
        QVERIFY(OpenIdle());
        AppendTo(Transcript(Dir_->path(), SID1), ContextRecords());
        QTRY_COMPARE_WITH_TIMEOUT(Categories().value("rows").toArray().size(),
                                  6, TIMEOUT_MS);
        QCOMPARE(Categories().value("state").toString(), "idle");
        QVERIFY(Backend_.Sends.isEmpty());
        // The same records once more: only the number tells the answers apart.
        const QJsonObject first = Categories();
        AppendTo(Transcript(Dir_->path(), SID1), ContextRecords());
        QTRY_COMPARE_WITH_TIMEOUT(Categories().value("count").toInt(), 2,
                                  TIMEOUT_MS);
        QCOMPARE(Categories().value("rows"), first.value("rows"));
        QCOMPARE(Categories().value("at"), first.value("at"));
    }

    void TheCategoriesAreNotReadWhileTheSessionWorksOrAsks_data() {
        QTest::addColumn<QString>("waitingFor");
        QTest::newRow("working") << QString();
        QTest::newRow("dialog") << "dialog open";
        QTest::newRow("permission") << "permission prompt";
    }
    void TheCategoriesAreNotReadWhileTheSessionWorksOrAsks() {
        QFETCH(QString, waitingFor);
        QVERIFY(OpenIdle());
        Agents({waitingFor.isEmpty()
                    ? Entry("s1", "working", SID1, "/work/p1", {}, "busy")
                    : Waiting(waitingFor)});
        const QJsonObject refused = ReadContext();
        QVERIFY2(refused.contains("error"),
                 QJsonDocument(refused).toJson().constData());
        QVERIFY(Backend_.Sends.isEmpty());
    }

    void AContextWithNoTableFails() {
        QVERIFY(OpenIdle());
        QVERIFY(ReadContext().contains("result"));
        AppendTo(Transcript(Dir_->path(), SID1),
                 ContextRecords().replace("| Category |", "| Kind |"));
        QTRY_COMPARE_WITH_TIMEOUT(Categories(), StateOnly("failed"),
                                  TIMEOUT_MS);
        // One that is read later takes the failure away.
        AppendTo(Transcript(Dir_->path(), SID1), ContextRecords());
        QTRY_COMPARE_WITH_TIMEOUT(Categories().value("state").toString(),
                                  "idle", TIMEOUT_MS);
    }

    void AContextWithNoAnswerFailsAtTheLimit() {
        QVERIFY(OpenIdle({"--switch-limit-ms", "1"}));
        QVERIFY(ReadContext().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Categories(), StateOnly("failed"),
                                  TIMEOUT_MS);
    }

    void AValueThatIsNotOneIsRefused() {
        QVERIFY(OpenIdle());
        const QList<QPair<QString, QJsonValue>> bad{
            {"model", ""},
            {"model", "a b"},
            {"model", "sonnet\n"},
            {"model", QString("a") + QChar(0x1b)},
            {"model", QString(129, u'x')},
            {"model", 5},
            {"effort", ""},
            {"effort", "extreme"},
            {"effort", "High"}};
        for (const auto& [key, value] : bad) {
            const QString command = key == "model" ? "claude.chat.setModel"
                                                   : "claude.chat.setEffort";
            const QJsonObject refused = Backend_.Run(
                command, QJsonObject{{"session", "s1"}, {key, value}});
            QCOMPARE(refused.value("error").toObject().value("code").toInt(),
                     -32602);
        }
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(SetSonnet().value("error").toObject().value("code").toInt(),
                 -32602);
        QVERIFY(Backend_.Sends.isEmpty());
    }

    void SendAndInterruptGoThroughSessionSend() {
        // The second Esc is in the pause whatever the speed of the machine.
        QVERIFY(StartBackend({"--interrupt-gap-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QJsonObject sent = Backend_.Run(
            "claude.chat.send",
            QJsonObject{{"session", "s1"}, {"text", "hello\nworld"}});
        QVERIFY2(sent.value("result").isNull() && sent.contains("result"),
                 QJsonDocument(sent).toJson().constData());
        QCOMPARE(Backend_.Sends.size(), 1);
        QCOMPARE(Backend_.Sends.at(0),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"paste", "hello\nworld"},
                              {"keys", QJsonArray{"Enter"}}}));
        const QJsonObject interrupted = Backend_.Run(
            "claude.chat.interrupt", QJsonObject{{"session", "s1"}});
        QVERIFY(interrupted.contains("result"));
        QCOMPARE(Backend_.Sends.size(), 2);
        QCOMPARE(Backend_.Sends.at(1),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"keys", QJsonArray{"Escape"}}}));
        // A second one within the pause sends no Esc.
        const QJsonObject again = Backend_.Run("claude.chat.interrupt",
                                               QJsonObject{{"session", "s1"}});
        QVERIFY(again.contains("result") && again.value("result").isNull());
        QCOMPARE(Backend_.Sends.size(), 2);
        // The text is checked.
        for (const QJsonValue& text :
             {QJsonValue(QString()), QJsonValue(QString("a") + QChar(0) + "b"),
              QJsonValue(QString(256 * 1024 + 1, u'x')), QJsonValue(5),
              QJsonValue(QJsonValue::Undefined)}) {
            QJsonObject args{{"session", "s1"}};
            if (!text.isUndefined()) {
                args.insert("text", text);
            }
            QCOMPARE(Backend_.Run("claude.chat.send", args)
                         .value("error")
                         .toObject()
                         .value("code")
                         .toInt(),
                     -32602);
        }
        QCOMPARE(Backend_.Sends.size(), 2);
    }

    void ADialogThatTookTheMessageIsNotSent_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("waitingFor");
        QTest::addColumn<QByteArray>("written");
        QTest::addColumn<bool>("sent");
        // Written only after the first look at the transcript.
        QTest::addColumn<bool>("late");
        const QByteArray typed =
            R"({"type":"user","promptSource":"typed","message":)"
            R"({"role":"user","content":"hi"}})"
            "\n";
        const QByteArray queued =
            R"({"type":"queue-operation","operation":"enqueue",)"
            R"("content":"hi"})"
            "\n";
        const QByteArray notification =
            R"({"type":"queue-operation","operation":"enqueue",)"
            R"("content":"<task-notification>x</task-notification>"})"
            "\n";
        // A message that Claude takes from its queue is an earlier one.
        const QByteArray taken =
            R"({"type":"user","promptSource":"queued","message":)"
            R"({"role":"user","content":"before"}})"
            "\n";
        const QByteArray absorbed =
            R"({"parentUuid":"a","type":"attachment","uuid":"b","attachment":)"
            R"({"type":"queued_command","prompt":"before","commandMode":)"
            R"("prompt","origin":{"kind":"human"}}})"
            "\n";
        // By hand, after the record Claude Code writes for a slash command
        // that ran: a string content with these tags and no `promptSource`.
        const QByteArray command =
            R"({"type":"user","message":{"role":"user","content":)"
            R"("<command-name>/compact</command-name>"}})"
            "\n";
        const QByteArray meta =
            R"({"type":"user","isMeta":true,"message":{"role":"user",)"
            R"("content":"<command-name>/compact</command-name>"}})"
            "\n";
        const QString permission = "permission prompt";
        const auto row =
            [&](const char* name, const char* text, const QString& waitingFor,
                const QByteArray& written, bool sent, bool late = false) {
                QTest::newRow(name)
                    << text << waitingFor << written << sent << late;
            };
        row("no record", "hi", permission, {}, false);
        row("a notification", "hi", permission, notification, false);
        row("typed", "hi", permission, typed, true);
        row("typed, written late", "hi", permission, typed, true, true);
        row("queued", "hi", permission, queued, true);
        row("an earlier one taken", "hi", permission, taken, false);
        row("an earlier one absorbed", "hi", permission, absorbed, false);
        row("command with a dialog of its own", "/model", "dialog open", {},
            true);
        row("command into a permission prompt", "/compact", permission, {},
            false);
        row("command that ran", "/compact", permission, command, true);
        row("command record of a meta", "/compact", permission, meta, false);
    }

    // A dialog that opened between the listing and the write: an error unless
    // the transcript got the message.
    void ADialogThatTookTheMessageIsNotSent() {
        QFETCH(QString, text);
        QFETCH(QString, waitingFor);
        QFETCH(QByteArray, written);
        QFETCH(bool, sent);
        QFETCH(bool, late);
        // Long enough for the late record to be there at the second look.
        QVERIFY(StartBackend({"--poll-ms", "600000", "--arrival-settle-ms",
                              late ? "2000" : "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const qsizetype runs = AgentsRuns();
        Backend_.HoldSends = true;
        const qint64 id = Backend_.Send(
            "claude.chat.send", QJsonObject{{"session", "s1"}, {"text", text}});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        // The text and Enter are one request.
        QCOMPARE(Backend_.Sends.at(0),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"paste", text},
                              {"keys", QJsonArray{"Enter"}}}));
        if (!late) {
            AppendTo(Transcript(Dir_->path(), SID1), written);
        }
        Agents({Entry("s1", "needs_input", SID1, "/work/p1", waitingFor)});
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        if (late) {
            // The status goes out with the second listing, which the first
            // look follows at once.
            QTRY_VERIFY_WITH_TIMEOUT(
                !Backend_.Of("claude.chat.s1.status").isEmpty() &&
                    Backend_.Of("claude.chat.s1.status")
                            .last()
                            .value("detail")
                            .toString() == waitingFor,
                TIMEOUT_MS);
            AppendTo(Transcript(Dir_->path(), SID1), written);
        }
        const QJsonObject result = Backend_.Await(id);
        QCOMPARE(result.contains("error"), !sent);
        if (!sent) {
            const QJsonObject error = result.value("error").toObject();
            QCOMPARE(error.value("message").toString(),
                     "May not have been sent: Claude asks for permission in "
                     "the terminal. Check there before you send it again.");
            QCOMPARE(error.value("data").toObject(),
                     (QJsonObject{{"unconfirmed", true}}));
        }
        // One listing before the write, one after it, and at most one for the
        // change of the transcript, which may come before the answer. While a
        // late record is awaited, there are more.
        if (!late) {
            const qsizetype listings = AgentsRuns() - runs;
            QVERIFY2(listings == 2 || listings == 3,
                     qPrintable(QString::number(listings)));
        }
    }

    // The bytes of a PNG are of no matter to the backend: a name for each.
    static QJsonObject Image(const QByteArray& bytes) {
        return {{"mime", "image/png"},
                {"data", QString::fromLatin1(bytes.toBase64())}};
    }

    QList<QFileInfo> Pictures(const QString& directory) const {
        return QDir(directory).entryInfoList(QDir::Files);
    }

    // The pictures are files first, each pasted alone as an escaped path, and
    // the text comes after them with its Enter.
    void PicturesAreFilesPastedAsPathsThenTheText() {
        const QString images = Path("pic dir (1)&x");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QByteArray first = QByteArray("\x89PNG-one");
        const QByteArray second = QByteArray("\x89PNG-two");
        const QJsonObject sent = Backend_.Run(
            "claude.chat.send",
            QJsonObject{{"session", "s1"},
                        {"text", "What color?"},
                        {"images", QJsonArray{Image(first), Image(second)}}});
        QVERIFY2(sent.value("result").isNull() && sent.contains("result"),
                 QJsonDocument(sent).toJson().constData());
        QCOMPARE(Backend_.Sends.size(), 3);
        const QString escapedDirectory =
            Dir_->path() + "/pic\\ dir\\ \\(1\\)\\&x/s1/";
        QStringList contents;
        for (int i = 0; i < 2; ++i) {
            const QJsonObject paste = Backend_.Sends.at(i);
            QCOMPARE(paste.keys(), (QStringList{"agent", "paste", "session"}));
            const QString text = paste.value("paste").toString();
            QVERIFY2(text.startsWith(escapedDirectory) && text.endsWith(".png"),
                     qUtf8Printable(text));
            QString path = text;
            path.remove('\\');
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            contents.append(QString::fromLatin1(file.readAll()));
            QCOMPARE(file.permissions(),
                     QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                         QFileDevice::ReadUser | QFileDevice::WriteUser);
        }
        QCOMPARE(contents, (QStringList{QString::fromLatin1(first),
                                        QString::fromLatin1(second)}));
        QCOMPARE(Backend_.Sends.at(2),
                 (QJsonObject{{"agent", "claude"},
                              {"session", "s1"},
                              {"paste", " What color?"},
                              {"keys", QJsonArray{"Enter"}}}));
        const auto directory = [](const QString& path) {
            return QFileInfo(path).permissions();
        };
        const QFileDevice::Permissions owner =
            QFileDevice::ReadOwner | QFileDevice::WriteOwner |
            QFileDevice::ExeOwner | QFileDevice::ReadUser |
            QFileDevice::WriteUser | QFileDevice::ExeUser;
        QCOMPARE(directory(images), owner);
        QCOMPARE(directory(images + "/s1"), owner);
        // A send without pictures is the one paste of the text.
        Backend_.Sends.clear();
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        QCOMPARE(Backend_.Sends.size(), 1);
        QCOMPARE(Backend_.Sends.at(0).value("paste").toString(), "hi");
    }

    // Pictures with no text: each is pasted as a path, then a space with its
    // Enter in one request, as a bare Enter approves a permission prompt.
    void PicturesAloneEndWithASpaceAndEnter() {
        const QString images = Path("pics");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        // An absent, a null and an empty text are the same: no text.
        const QList<QJsonObject> alike{
            {{"session", "s1"}},
            {{"session", "s1"}, {"text", QJsonValue::Null}},
            {{"session", "s1"}, {"text", ""}}};
        for (QJsonObject args : alike) {
            Backend_.Sends.clear();
            args.insert("images", QJsonArray{Image("a"), Image("b")});
            const QJsonObject sent = Backend_.Run("claude.chat.send", args);
            QVERIFY2(sent.contains("result") && !sent.contains("error"),
                     QJsonDocument(sent).toJson().constData());
            QCOMPARE(Backend_.Sends.size(), 3);
            for (int i = 0; i < 2; ++i) {
                QVERIFY(Backend_.Sends.at(i).contains("paste"));
                QVERIFY(!Backend_.Sends.at(i).contains("keys"));
            }
            QCOMPARE(Backend_.Sends.at(2),
                     (QJsonObject{{"agent", "claude"},
                                  {"session", "s1"},
                                  {"paste", " "},
                                  {"keys", QJsonArray{"Enter"}}}));
        }
    }

    // Nothing to send: no text and no pictures, or text that is not text.
    void NothingToSendIsRefused() {
        const QString images = Path("pics");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QList<QJsonObject> bad{
            {{"session", "s1"}},
            {{"session", "s1"}, {"text", ""}},
            {{"session", "s1"}, {"text", ""}, {"images", QJsonArray{}}},
            {{"session", "s1"}, {"text", QJsonValue::Null}},
            {{"session", "s1"},
             {"text", 5},
             {"images", QJsonArray{Image("a")}}}};
        for (const QJsonObject& args : bad) {
            QElapsedTimer timer;
            timer.start();
            const QJsonObject refused = Backend_.Run("claude.chat.send", args);
            QVERIFY2(
                refused.value("error").toObject().value("code").toInt() ==
                    -32602,
                qUtf8Printable(Failure(bad.indexOf(args), timer, refused)));
        }
        QVERIFY(Backend_.Sends.isEmpty());
        QVERIFY(!QFileInfo::exists(images));
    }

    void AnImageThatIsNotAcceptedLeavesNoFileAndNoPaste() {
        const QString images = Path("pics");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QByteArray big(5 * 1024 * 1024 + 1, 'x');
        const QByteArray four(3584 * 1024, 'x');
        QJsonArray tooMany;
        for (int i = 0; i < 9; ++i) {
            tooMany.append(Image("x"));
        }
        const QList<QJsonValue> bad{
            QJsonArray{Image(big)},
            // Each is within the limit, all of them are not.
            QJsonArray{Image(four), Image(four), Image(four)},
            QJsonArray{QJsonObject{{"mime", "image/png"}, {"data", "!!!"}}},
            QJsonArray{QJsonObject{{"mime", "image/png"}, {"data", ""}}},
            QJsonArray{QJsonObject{{"mime", "image/png"}, {"data", 5}}},
            QJsonArray{QJsonObject{{"mime", "text/html"}, {"data", "eA=="}}},
            QJsonArray{"eA=="}, tooMany, QJsonValue("eA==")};
        for (const QJsonValue& given : bad) {
            QElapsedTimer timer;
            timer.start();
            const QJsonObject refused = Backend_.Run(
                "claude.chat.send",
                QJsonObject{
                    {"session", "s1"}, {"text", "hi"}, {"images", given}});
            QVERIFY2(
                refused.value("error").toObject().value("code").toInt() ==
                    -32602,
                qUtf8Printable(Failure(bad.indexOf(given), timer, refused)));
        }
        QVERIFY(Backend_.Sends.isEmpty());
        QVERIFY(!QFileInfo::exists(images));
    }

    // A backslash does not make a control character safe: a path with one is
    // not pasted, nor anything after it.
    void APathWithAControlCharacterSendsNothing() {
        const QString images = Path("pics\nx");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QJsonObject refused = Backend_.Run(
            "claude.chat.send",
            QJsonObject{{"session", "s1"},
                        {"text", "hi"},
                        {"images", QJsonArray{Image("a"), Image("b")}}});
        QVERIFY(refused.contains("error"));
        QVERIFY(Backend_.Sends.isEmpty());
        QVERIFY(Pictures(images + "/s1").isEmpty());
        // Refused before any file or directory is made.
        QVERIFY(!QFileInfo::exists(images));
    }

    // The files of a session go when the listing no longer has it, and those
    // of a session that went while the backend was off go at its first listing.
    void PicturesGoWithTheirSession() {
        const QString images = Path("pics");
        Agents({Entry("s1", "working", SID1), Entry("s2", "idle", SID2)});
        QVERIFY(QDir().mkpath(images + "/gone"));
        const QString old = "0b6d9c1e-7a52-4f0b-9a3e-1c2d3e4f5a6b.png";
        WriteFile(images + "/gone/" + old, "x");
        // Not ours: a directory that is no session id, and a file that is no
        // picture of ours. Neither is touched, nor the directory of the file.
        WriteFile(images + "/not a session/photo.png", "x");
        WriteFile(images + "/other/notes.txt", "x");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(images + "/gone"),
                                 TIMEOUT_MS);
        QVERIFY(QFileInfo::exists(images + "/not a session/photo.png"));
        QVERIFY(QFileInfo::exists(images + "/other/notes.txt"));
        for (const QString session : {"s1", "s2"}) {
            QVERIFY(Backend_
                        .Run("claude.chat.send",
                             QJsonObject{{"session", session},
                                         {"text", "hi"},
                                         {"images", QJsonArray{Image("a")}}})
                        .contains("result"));
        }
        QCOMPARE(Pictures(images + "/s1").size(), 1);
        QCOMPARE(Pictures(images + "/s2").size(), 1);
        Agents({Entry("s2", "idle", SID2)});
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(images + "/s1"),
                                 TIMEOUT_MS);
        QCOMPARE(Pictures(images + "/s2").size(), 1);
    }

    // The text and Enter wait for the attachment of the last picture: they
    // are sent after a pause that starts when the last paste is answered, and
    // the backend is not blocked meanwhile (another command is answered).
    // The pause is the flag's, long here so that no clock decides the order.
    void TheTextWaitsForTheLastPictureAndTheBackendDoesNot() {
        const QString images = Path("pics");
        // A pause that does not end in the test: what goes after it is in
        // the tests with a pause of 1 ms.
        QVERIFY(StartBackend({"--images-dir", images, "--paste-settle-ms",
                              "600000", "--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Backend_.HoldSends = true;
        const qint64 id = Backend_.Send(
            "claude.chat.send",
            QJsonObject{{"session", "s1"},
                        {"text", "hi"},
                        {"images", QJsonArray{Image("a"), Image("b")}}});
        // The first paste, held: nothing after it before it is answered.
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 2, TIMEOUT_MS);
        // The last picture is pasted and answered; the text is on the timer.
        QVERIFY(Backend_.Sends.at(1).contains("paste"));
        QVERIFY(!Backend_.Sends.at(1).contains("keys"));
        // Another command is answered while the timer runs, and the text has
        // not been sent when it is.
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(Backend_.Sends.size(), 2);
        QVERIFY(!Backend_.Answered(id));
    }

    // A permission prompt that opened during the pause gets no Enter: the
    // state is read again before the text.
    void ASessionBlockedDuringThePauseGetsNoText() {
        const QString images = Path("pics");
        QVERIFY(StartBackend({"--images-dir", images, "--paste-settle-ms", "1",
                              "--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Backend_.HoldSends = true;
        const qint64 id =
            Backend_.Send("claude.chat.send",
                          QJsonObject{{"session", "s1"},
                                      {"text", "hi"},
                                      {"images", QJsonArray{Image("a")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        Agents({Entry("s1", "needs_input", SID1, "/work/p1",
                      "permission prompt")});
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        const QJsonObject sent = Backend_.Await(id);
        QCOMPARE(
            sent.value("error").toObject().value("message").toString(),
            "Claude asks for permission in the terminal; the images are in "
            "the input of the terminal, continue there");
        QCOMPARE(Backend_.Sends.size(), 1);
    }

    // A second send while the first one pastes is refused, not mixed into
    // it; once the first is answered the session takes sends again.
    void ASendWhileAnotherOneIsUnderWayIsRefused() {
        const QString images = Path("pics");
        QVERIFY(StartBackend({"--images-dir", images, "--paste-settle-ms", "1",
                              "--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Backend_.HoldSends = true;
        const qint64 first =
            Backend_.Send("claude.chat.send",
                          QJsonObject{{"session", "s1"},
                                      {"text", "a"},
                                      {"images", QJsonArray{Image("a")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Sends.size(), 1, TIMEOUT_MS);
        const QJsonObject refused = Backend_.Run(
            "claude.chat.send", QJsonObject{{"session", "s1"}, {"text", "b"}});
        QCOMPARE(refused.value("error").toObject().value("message").toString(),
                 "a message is still being sent to this session; try again");
        QCOMPARE(Backend_.Sends.size(), 1);
        Backend_.HoldSends = false;
        Backend_.Answer(Backend_.HeldSends.takeFirst(), QJsonValue());
        const QJsonObject sent = Backend_.Await(first);
        QVERIFY2(sent.contains("result"), QJsonDocument(sent).toJson());
        QCOMPARE(Backend_.Sends.size(), 2);
        QCOMPARE(Backend_.Sends.at(1).value("paste").toString(), " a");
        const QJsonObject again = Backend_.Run(
            "claude.chat.send", QJsonObject{{"session", "s1"}, {"text", "c"}});
        QVERIFY2(again.contains("result"), QJsonDocument(again).toJson());
        QCOMPARE(Backend_.Sends.last().value("paste").toString(), "c");
    }

    // A paste that fails after another one went: the error says that some of
    // the images may be in the input of the terminal already. A failure of the
    // first one says nothing of the kind.
    void AFailureInTheMiddleOfThePastesSaysSo() {
        const QString images = Path("pics");
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        Backend_.SendError = {{"code", -32603}, {"message", "terminal gone"}};
        const QJsonObject args{{"session", "s1"},
                               {"text", "hi"},
                               {"images", QJsonArray{Image("a"), Image("b")}}};
        Backend_.SendErrorAt = 1;
        const QString middle = Backend_.Run("claude.chat.send", args)
                                   .value("error")
                                   .toObject()
                                   .value("message")
                                   .toString();
        QVERIFY2(middle.startsWith("terminal gone") &&
                     middle.contains("may already be in the input"),
                 qUtf8Printable(middle));
        QCOMPARE(Backend_.Sends.size(), 2);
        Backend_.Sends.clear();
        Backend_.SendErrorAt = 0;
        const QString first = Backend_.Run("claude.chat.send", args)
                                  .value("error")
                                  .toObject()
                                  .value("message")
                                  .toString();
        QCOMPARE(first, QString("terminal gone"));
        QCOMPARE(Backend_.Sends.size(), 1);
    }

    // A directory given by --images-dir that exists keeps its mode: only the
    // directory of the session is ours to restrict.
    void AnExistingRootKeepsItsMode() {
        const QString images = Path("shared");
        QVERIFY(QDir().mkpath(images));
        QVERIFY(QFile::setPermissions(
            images, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                        QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                        QFileDevice::ExeGroup));
        const auto before = QFileInfo(images).permissions();
        QVERIFY(
            StartBackend({"--images-dir", images, "--paste-settle-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"},
                                     {"images", QJsonArray{Image("a")}}})
                    .contains("result"));
        QCOMPARE(QFileInfo(images).permissions(), before);
        QCOMPARE(QFileInfo(images + "/s1").permissions(),
                 QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                     QFileDevice::ExeOwner | QFileDevice::ReadUser |
                     QFileDevice::WriteUser | QFileDevice::ExeUser);
    }

    // An open dialog (`waitingFor`) is not sent to, even if the last poll said
    // otherwise: the state is of a run of `claude agents` of its own.
    void SendIsRefusedWhileADialogIsOpen() {
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        const qsizetype runs = AgentsRuns();
        const QList<QPair<QString, QString>> cases{
            {"permission prompt", "Claude asks for permission in the terminal"},
            {"input needed", "Claude asks a question in the terminal"},
            {"sandbox request", "A dialog is open in the terminal"}};
        qsizetype expected = runs;
        for (const auto& [waitingFor, message] : cases) {
            Agents({Entry("s1", "needs_input", SID1, "/work/p1", waitingFor)});
            const QJsonObject refused =
                Backend_.Run("claude.chat.send",
                             QJsonObject{{"session", "s1"}, {"text", "hi"}});
            QCOMPARE(refused.value("error").toObject().value("code").toInt(),
                     -32603);
            QCOMPARE(
                refused.value("error").toObject().value("message").toString(),
                message);
            QCOMPARE(AgentsRuns(), ++expected);
        }
        QVERIFY(Backend_.Sends.isEmpty());
    }

    // `blocked` without `waitingFor` (a question in plain text) takes a
    // prompt like any other session.
    void ABlockedSessionWithoutADialogTakesASend() {
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        Agents({Entry("s1", "needs_input", SID1)});
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        QVERIFY(!Backend_.Sends.isEmpty());
    }

    // The listing that a send made is the state of the chat, not only the
    // answer of the check: the dialog that was answered in the terminal is
    // gone from the status without waiting for the poll.
    void TheListingOfASendUpdatesTheStatus() {
        Agents({Entry("s1", "needs_input", SID1, "/work/p1", "input needed")});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QCOMPARE(Backend_.Open()
                     .value("result")
                     .toObject()
                     .value("status")
                     .toObject()
                     .value("detail")
                     .toString(),
                 "input needed");
        Agents({Entry("s1", "idle", SID1)});
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.LastStatus(), "idle", TIMEOUT_MS);
    }

    // The status carries the model of the last assistant message and the last
    // permission mode of the transcript, from the open on and with each write
    // that changes them.
    void TheStatusCarriesTheModelAndTheModeOfTheTranscript() {
        const auto assistant = [](const char* model) {
            return QStringLiteral(
                       "{\"message\":{\"model\":\"%1\",\"id\":\"m\",\"role\":"
                       "\"assistant\",\"content\":[]},\"type\":\"assistant\"}"
                       "\n")
                .arg(QString::fromLatin1(model));
        };
        const auto mode = [](const char* name) {
            return QStringLiteral(
                       "{\"type\":\"permission-mode\",\"permissionMode\":\"%"
                       "1\"}\n")
                .arg(QString::fromLatin1(name));
        };
        Touch(SID1, mode("acceptEdits") + assistant("claude-opus-5-5") +
                        assistant("claude-sonnet-5-5"));
        QVERIFY(StartBackend());
        const QJsonObject status = Backend_.Open()
                                       .value("result")
                                       .toObject()
                                       .value("status")
                                       .toObject();
        QCOMPARE(status.value("model").toString(), "claude-sonnet-5-5");
        QCOMPARE(status.value("mode").toString(), "acceptEdits");
        Touch(SID1, mode("plan") + assistant("claude-opus-5-5"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Of("claude.chat.s1.status").size() >= 1 &&
                Backend_.Of("claude.chat.s1.status").last().value("mode") ==
                    "plan",
            TIMEOUT_MS);
        const QJsonObject later = Backend_.Of("claude.chat.s1.status").last();
        QCOMPARE(later.value("model").toString(), "claude-opus-5-5");
        QCOMPARE(later.value("modelName").toString(), "Opus 5.5");
    }

    // An assistant record in the shape of Claude Code 2.1.x
    // (tests/fixtures/claude_acp/reply_real.jsonl, ids cut): `effort` and
    // `perTurnEffort` are top-level fields after `message`.
    static QString Answer(const QString& top, const QString& content = {},
                          bool sidechain = false) {
        return QStringLiteral(
                   "{\"parentUuid\":null,\"isSidechain\":%1,\"message\":{"
                   "\"model\":\"claude-opus-5-5\",\"id\":\"m\",\"type\":"
                   "\"message\",\"role\":\"assistant\",\"content\":[%2],"
                   "\"usage\":{\"input_tokens\":6,"
                   "\"cache_creation_input_tokens\":1000,"
                   "\"cache_read_input_tokens\":19000,\"output_tokens\":7}},"
                   "\"type\":\"assistant\",\"uuid\":\"u\"%3}\n")
            .arg(sidechain ? "true" : "false", content, top);
    }

    // `effort` and `context` of the status are of the last answer of the
    // session; the window is the hook's when it has reported one.
    void TheStatusCarriesTheEffortAndTheContextOfTheLastAnswer() {
        Touch(SID1,
              "{\"type\":\"permission-mode\",\"permissionMode\":"
              "\"plan\"}\n");
        QVERIFY(StartBackend());
        const QJsonObject empty = Backend_.Open()
                                      .value("result")
                                      .toObject()
                                      .value("status")
                                      .toObject();
        QVERIFY(!empty.contains("effort"));
        QVERIFY(!empty.contains("context"));

        Touch(SID1, Answer(",\"effort\":\"high\",\"perTurnEffort\":\"low\"") +
                        Answer(",\"effort\":\"xhigh\"", {}, true));
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusObject().value("effort"), "high",
                                  TIMEOUT_MS);
        // 20006 of the 400k auto-compact window of a 1M model.
        QJsonObject context{{"tokens", 20006},
                            {"cacheRead", 19000},
                            {"window", 1000000},
                            {"compactWindow", 400000},
                            {"usedPercentage", 5}};
        QCOMPARE(LastStatusObject().value("context").toObject(), context);

        QVERIFY(Backend_
                    .Run("claude.chat.window",
                         QJsonObject{{"session_id", SID1},
                                     {"model", "claude-opus-5-5"},
                                     {"context_window_size", 200000}})
                    .contains("result"));
        context.insert("window", 200000);
        context.insert("compactWindow", 200000);
        context.insert("usedPercentage", 10);
        QTRY_COMPARE_WITH_TIMEOUT(
            LastStatusObject().value("context").toObject(), context,
            TIMEOUT_MS);

        // The key in the input of a tool is not the effort of the record.
        const QString tool =
            "{\"type\":\"tool_use\",\"id\":\"t\",\"name\":\"mcp__x\","
            "\"input\":{\"effort\":\"max\"}}";
        Touch(SID1, Answer(",\"effort\":\"low\"", tool));
        QTRY_COMPARE_WITH_TIMEOUT(LastStatusObject().value("effort"), "low",
                                  TIMEOUT_MS);

        // No field of its own: no key, whatever the input of a tool says.
        Touch(SID1, Answer({}, tool));
        QTRY_VERIFY_WITH_TIMEOUT(!LastStatusObject().contains("effort"),
                                 TIMEOUT_MS);
    }

    // The numbers of the answer before a compaction are not of the context
    // that is there after it.
    void NoContextBetweenACompactionAndTheNextAnswer() {
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        Touch(SID1, Answer({}));
        QTRY_VERIFY_WITH_TIMEOUT(LastStatusObject().contains("context"),
                                 TIMEOUT_MS);
        // A record of Claude Code 2.1.x, cut to what the scan reads.
        Touch(SID1,
              "{\"parentUuid\":null,\"isSidechain\":false,\"type\":"
              "\"system\",\"subtype\":\"compact_boundary\",\"content\":"
              "\"Conversation compacted\",\"uuid\":\"c\"}\n");
        QTRY_VERIFY_WITH_TIMEOUT(!LastStatusObject().contains("context"),
                                 TIMEOUT_MS);
        Touch(SID1, Answer({}));
        QTRY_VERIFY_WITH_TIMEOUT(LastStatusObject().contains("context"),
                                 TIMEOUT_MS);
    }

    // A window whose time has come leaves `status.limits`, with no wait for
    // the poll (an hour away).
    void AWindowThatExpiresLeavesTheStatus() {
        // five_hour resets 1 s after the clock, seven_day 10 s.
        Quota(QJsonArray{Step(Pools(23.5, 41.2, 1))});
        QVERIFY(StartBackend({"--quota-poll-ms", "3600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            LastStatusObject().value("limits").toObject().contains("fiveHour"),
            TIMEOUT_MS);
        SetClock(CLOCK + 1);
        QTRY_COMPARE_WITH_TIMEOUT(
            LastStatusObject().value("limits").toObject().keys(),
            QStringList{"sevenDay"}, TIMEOUT_MS);
    }

    // The chat of a subagent, `<session>--<call>`: the transcript that the meta
    // ties to the call, read by an adapter of its own without the
    // `isSidechain` marks (the fake one gives nothing for a file that has
    // them, as the real one does). It is only read, and it is done when the
    // meta says so.
    void TheChatOfASubagentIsReadFromItsOwnTranscript() {
        const QString chat = "s1--toolu_a";
        const QString sid =
            QUuid::createUuidV5(QUuid(), chat).toString(QUuid::WithoutBraces);
        const QString files =
            Transcript(Dir_->path(), SID1).chopped(6) + "/subagents/agent-";
        QFile fixture(QStringLiteral(FIXTURES_DIR) +
                      "/claude_acp/agent_call.subagent.jsonl");
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        const QByteArray records = fixture.readAll();
        QVERIFY(records.contains("\"isSidechain\":true"));
        Touch(SID1);
        WriteFile(files + "b2.meta.json", R"({"toolUseId":"toolu_b"})");
        WriteFile(files + "b2.jsonl", "{}\n");
        WriteFile(files + "a1.meta.json", R"({"toolUseId":"toolu_a"})");
        WriteFile(files + "a1.jsonl", records);
        Script(sid, {Play("agent_call.subagent.updates.ndjson")});
        QVERIFY(StartBackend());
        const QJsonObject opened =
            Backend_.OpenWithNoStatusLine(chat).value("result").toObject();
        QStringList kinds;
        for (const QJsonValue& item : opened.value("items").toArray()) {
            kinds.append(item.toObject().value("kind").toString());
        }
        QCOMPARE(kinds, (QStringList{"user", "tool", "assistant"}));
        const QJsonObject status = opened.value("status").toObject();
        QCOMPARE(status.value("state").toString(), "working");
        QVERIFY(!status.contains("models"));
        QVERIFY(!status.contains("categories"));
        QCOMPARE(Backend_
                     .Run("claude.chat.send",
                          QJsonObject{{"session", chat}, {"text", "hi"}})
                     .value("error")
                     .toObject()
                     .value("code")
                     .toInt(),
                 -32602);
        QVERIFY(Backend_.Sends.isEmpty());
        // What the subagent writes later is read too.
        const qsizetype reads = ReadsOf(sid);
        QFile own(files + "a1.jsonl");
        QVERIFY(own.open(QIODevice::WriteOnly | QIODevice::Append));
        own.write(records.split('\n').last(2).first() + '\n');
        own.close();
        QTRY_VERIFY_WITH_TIMEOUT(ReadsOf(sid) > reads, TIMEOUT_MS);
        WriteFile(files + "a1.meta.json",
                  R"({"toolUseId":"toolu_a","finished":true})");
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.chat." + chat + ".status").isEmpty() &&
                Backend_.Of("claude.chat." + chat + ".status")
                        .last()
                        .value("state") == "done",
            TIMEOUT_MS);
        // The copy it is read from goes with the last close, and the next open
        // makes a new one.
        const auto copies = [&] {
            int found = 0;
            QDirIterator it(Path("tmp"), {sid + ".jsonl"}, QDir::Files,
                            QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                ++found;
            }
            return found;
        };
        QVERIFY(Backend_.OpenWithNoStatusLine(chat).contains("result"));
        QVERIFY(Backend_.Close(chat).contains("result"));
        QCOMPARE(copies(), 1);
        QVERIFY(Backend_.Close(chat).contains("result"));
        QCOMPARE(copies(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !Alive(Starts().last().value("pid").toInteger()), TIMEOUT_MS);
        QCOMPARE(Backend_.OpenWithNoStatusLine(chat)
                     .value("result")
                     .toObject()
                     .value("items")
                     .toArray()
                     .size(),
                 3);
        QCOMPARE(copies(), 1);
        QVERIFY(Backend_.Close(chat).contains("result"));
        // A session that is not in the listing has no subagents.
        QCOMPARE(Backend_.OpenWithNoStatusLine("nope--toolu_a")
                     .value("error")
                     .toObject()
                     .value("code")
                     .toInt(),
                 -32602);
    }

    // The status carries the background work of the transcript, in the open
    // and as an event when a write starts or ends one: a running subagent and
    // shell, then the shell exits with an error and the subagent is done.
    void TheStatusCarriesTheBackgroundWorkOfTheTranscript() {
        const QString now =
            QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        const auto line = [&](const QString& body) {
            return QStringLiteral("{\"timestamp\":\"%1\",%2}\n").arg(now, body);
        };
        const auto use = [&](const QString& name, const QString& id,
                             const QString& input) {
            return line(
                QStringLiteral("\"type\":\"assistant\",\"isSidechain\":false,"
                               "\"message\":{\"model\":\"claude-opus-5-5\","
                               "\"role\":\"assistant\",\"content\":[{\"type\":"
                               "\"tool_use\",\"id\":\"%1\",\"name\":\"%2\","
                               "\"input\":%3}]}")
                    .arg(id, name, input));
        };
        const auto named = [&](const QString& id, const QString& field,
                               const QString& task) {
            return line(
                QStringLiteral(
                    "\"type\":\"user\",\"isSidechain\":false,"
                    "\"toolUseResult\":{\"%2\":\"%3\"},\"message\":{"
                    "\"role\":\"user\",\"content\":[{\"type\":\"tool_result\","
                    "\"tool_use_id\":\"%1\",\"content\":\"ok\"}]}")
                    .arg(id, field, task));
        };
        Touch(SID1,
              use("Agent", "toolu_a",
                  R"({"description":"Write tests","run_in_background":true})") +
                  named("toolu_a", "agentId", "agent1") +
                  use("Bash", "toolu_s",
                      R"({"command":"make","run_in_background":true})") +
                  named("toolu_s", "backgroundTaskId", "shell1"));
        QVERIFY(StartBackend());
        const QJsonArray work = Backend_.Open()
                                    .value("result")
                                    .toObject()
                                    .value("status")
                                    .toObject()
                                    .value("work")
                                    .toArray();
        QCOMPARE(work.size(), 2);
        QCOMPARE(work[0].toObject().value("kind").toString(), "agent");
        QCOMPARE(work[0].toObject().value("title").toString(), "Write tests");
        QVERIFY(work[0].toObject().value("background").toBool());
        QCOMPARE(work[1].toObject().value("kind").toString(), "shell");
        QCOMPARE(work[1].toObject().value("title").toString(), "make");
        Touch(
            SID1,
            line(QStringLiteral(
                "\"type\":\"user\",\"isSidechain\":false,\"message\":{"
                "\"role\":\"user\",\"content\":\"<task-notification>\\n"
                "<task-id>shell1</task-id>\\n<tool-use-id>toolu_s</tool-use-id>"
                "\\n<status>failed</status>\\n<summary>Background command "
                "\\\"make\\\" failed with exit code 2</summary>\\n"
                "</task-notification>\"}")) +
                line(QStringLiteral(
                    "\"type\":\"user\",\"isSidechain\":false,\"message\":{"
                    "\"role\":\"user\",\"content\":\"<task-notification>\\n"
                    "<task-id>agent1</task-id>\\n<tool-use-id>toolu_a"
                    "</tool-use-id>\\n<status>completed</status>\\n<summary>"
                    "Agent \\\"Write tests\\\" finished</summary>\\n"
                    "</task-notification>\"}")));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.chat.s1.status").isEmpty() &&
                Backend_.Of("claude.chat.s1.status")
                        .last()
                        .value("work")
                        .toArray()
                        .size() == 1,
            TIMEOUT_MS);
        const QJsonObject shell = Backend_.Of("claude.chat.s1.status")
                                      .last()
                                      .value("work")
                                      .toArray()[0]
                                      .toObject();
        QCOMPARE(shell.value("id").toString(), "toolu_s");
        QCOMPARE(shell.value("outcome").toString(), "exit 2");
        QVERIFY(shell.value("failed").toBool());
    }

    // The status line of Claude Code under the input: the user's command runs
    // with the JSON on stdin and its output is in `status`; a new assistant
    // message and a change of the setting run it again.
    void TheStatusLineRunsAndRunsAgainOnAMessageAndOnTheSetting() {
        WriteStatusScript("first.sh",
                          "printf 'hello \\033[32mgreen\\033[0m\\n'");
        WriteStatusScript("second.sh", "echo second");
        WriteStatusSetting("config/settings.json", Path("first.sh"));
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "hello green", TIMEOUT_MS);
        const QJsonObject green =
            StatusRows().first().toArray().last().toObject();
        QCOMPARE(green.value("fg").toInt(-1), 2);
        QCOMPARE(StatusRuns(), QStringList{"80"});
        const QJsonObject first = StatusStdin();
        QCOMPARE(first.value("session_id").toString(), SID1);
        QCOMPARE(first.value("cwd").toString(), "/work/p1");
        QCOMPARE(first.value("workspace").toObject().value("project_dir"),
                 "/work/p1");
        QCOMPARE(first.value("transcript_path").toString(),
                 Transcript(Dir_->path(), SID1));
        // What roost cannot know is absent.
        QVERIFY(!first.contains("cost"));
        QVERIFY(!first.contains("rate_limits"));
        QVERIFY(!first.contains("context_window"));

        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusRuns().size(), 2, TIMEOUT_MS);
        const QJsonObject later = StatusStdin();
        QCOMPARE(later.value("model").toObject().value("id").toString(),
                 "claude-opus-5-5");
        QCOMPARE(later.value("model").toObject().value("display_name"),
                 "Opus 5.5");
        QCOMPARE(later.value("context_window")
                     .toObject()
                     .value("total_input_tokens")
                     .toInt(),
                 20006);

        WriteStatusSetting("config/settings.json", Path("second.sh"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "second", TIMEOUT_MS);
        QCOMPARE(StatusRuns().size(), 3);

        // The setting is gone: no row.
        QVERIFY(QFile::remove(Path("config/settings.json")));
        QTRY_VERIFY_WITH_TIMEOUT(StatusRows().isEmpty(), TIMEOUT_MS);
    }

    // The Stop hook of the roost plugin reports the window of the model: the
    // status line gets it instead of the table's, and a malformed report is
    // refused and changes nothing.
    void TheWindowOfTheStopHookIsInTheStatusLine() {
        WriteStatusScript("window.sh", "echo window");
        WriteStatusSetting("config/settings.json", Path("window.sh"));
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusRuns().size(), 1, TIMEOUT_MS);
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusRuns().size(), 2, TIMEOUT_MS);
        // The table says 1M for claude-opus-5-5: 20006 of 400k.
        QJsonObject context = StatusStdin().value("context_window").toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 1000000);
        QCOMPARE(context.value("used_percentage").toInt(), 5);

        // The input of the hook as documented (CHANGELOG 2.1.345, sdk.d.ts of
        // @anthropic-ai/claude-agent-sdk 0.3.348): `model` and
        // `context_window.context_window_size`; the helper passes these three.
        const QJsonObject reported{{"session_id", SID1},
                                   {"model", "claude-opus-5-5"},
                                   {"context_window_size", 200000}};
        QVERIFY(
            Backend_.Run("claude.chat.window", reported).contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusRuns().size(), 3, TIMEOUT_MS);
        context = StatusStdin().value("context_window").toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 200000);
        QCOMPARE(context.value("used_percentage").toInt(), 10);

        for (const QJsonValue& bad :
             {QJsonValue(0), QJsonValue(-5), QJsonValue(1.5),
              QJsonValue(1000000000), QJsonValue("1000000"), QJsonValue()}) {
            QJsonObject wrong = reported;
            wrong.insert("context_window_size", bad);
            QVERIFY(
                Backend_.Run("claude.chat.window", wrong).contains("error"));
        }
        QJsonObject longModel = reported;
        longModel.insert("model", QString(1000, 'm'));
        QVERIFY(
            Backend_.Run("claude.chat.window", longModel).contains("error"));
        // A session with no chat: nothing to keep, no error.
        QJsonObject other = reported;
        other.insert("session_id", "99999999-9999-4999-8999-999999999999");
        QVERIFY(Backend_.Run("claude.chat.window", other).contains("result"));
        // The barrier: a run that a refused report would have caused comes
        // before this one.
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusRuns().size(), 4, TIMEOUT_MS);
        QCOMPARE(StatusStdin()
                     .value("context_window")
                     .toObject()
                     .value("context_window_size")
                     .toInt(),
                 200000);
    }

    int StatusWindow() const {
        return StatusStdin()
            .value("context_window")
            .toObject()
            .value("context_window_size")
            .toInt();
    }
    // A write of the assistant of `sid` with the model `model`.
    void AnAssistantMessageOf(const QString& sid, const QString& model) {
        Touch(sid, "{\"message\":{\"model\":\"" + model +
                       "\",\"usage\":{\"input_tokens\":6,"
                       "\"cache_creation_input_tokens\":1000,"
                       "\"cache_read_input_tokens\":19000,"
                       "\"output_tokens\":7}},\"type\":\"assistant\"}\n");
    }

    // `/model`: the window of the hook is of the model it came with; when the
    // transcript shows another model the table decides again.
    void AModelSwitchDropsTheWindowOfTheHook() {
        WriteStatusScript("window.sh", "echo window");
        WriteStatusSetting("config/settings.json", Path("window.sh"));
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 1000000, TIMEOUT_MS);
        QVERIFY(Backend_
                    .Run("claude.chat.window",
                         QJsonObject{{"session_id", SID1},
                                     {"model", "claude-opus-5-5"},
                                     {"context_window_size", 200000}})
                    .contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 200000, TIMEOUT_MS);
        AnAssistantMessageOf(SID1, "claude-opus-4-7");
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 1000000, TIMEOUT_MS);
    }

    // `/clear` is another transcript: the window of the old one goes.
    void ANewTranscriptDropsTheWindowOfTheHook() {
        WriteStatusScript("window.sh", "echo window");
        WriteStatusSetting("config/settings.json", Path("window.sh"));
        Agents({Entry("s1", "working", SID1)});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 1000000, TIMEOUT_MS);
        QVERIFY(Backend_
                    .Run("claude.chat.window",
                         QJsonObject{{"session_id", SID1},
                                     {"model", "claude-opus-5-5"},
                                     {"context_window_size", 200000}})
                    .contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 200000, TIMEOUT_MS);
        AnAssistantMessageOf(SID2, "claude-opus-5-5");
        Agents({Entry("s1", "working", SID2)});
        QTRY_COMPARE_WITH_TIMEOUT(StatusWindow(), 1000000, TIMEOUT_MS);
    }

    // A command that never ends is killed with what it started, and the chat
    // goes on.
    void AHangingStatusLineIsKilled() {
        WriteStatusScript("hang.sh", "echo $$ > \"" + Path("pid-sh") +
                                         "\"\nsleep 600 &\necho $! > \"" +
                                         Path("pid-sleep") + "\"\nwait");
        WriteStatusSetting("config/settings.json", Path("hang.sh"));
        QVERIFY(StartBackend({"--status-line-timeout-ms", "1500"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The barrier: the run ended by its timeout.
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.LogHas("did not finish in"),
                                 TIMEOUT_MS);
        // If the script got as far as writing its pids before that (pid-sleep
        // is the last of them), none of the two is left. The kill of the whole
        // group is proved by ANewRunCancelsTheOneInFlight, which waits for
        // the pids.
        if (QFileInfo(Path("pid-sleep")).size() > 0) {
            const auto pidOf = [this](const char* name) {
                QFile file(Path(name));
                return file.open(QIODevice::ReadOnly)
                           ? file.readAll().trimmed().toInt()
                           : 0;
            };
            for (const char* name : {"pid-sh", "pid-sleep"}) {
                const int pid = pidOf(name);
                QVERIFY(pid > 1);
                QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) != 0 && errno == ESRCH,
                                         TIMEOUT_MS);
            }
        }
        QVERIFY(StatusRows().isEmpty());
        // The backend still answers.
        QVERIFY(Backend_
                    .Run("claude.chat.history",
                         QJsonObject{{"session", "s1"}, {"before", 100}})
                    .contains("result"));
    }

    // A new trigger cancels the run in flight: what it prints never shows, and
    // it is killed with what it started.
    void ANewRunCancelsTheOneInFlight() {
        WriteStatusScript("slow.sh",
                          "if [ \"$(wc -l < \"" + Path("status-runs.log") +
                              "\")\" -le 1 ]; then\necho $$ > \"" +
                              Path("pid-sh") + "\"\nsleep 600 &\necho $! > \"" +
                              Path("pid-sleep") +
                              "\"\nwait\necho slow\nelse\necho fast\nfi");
        WriteStatusSetting("config/settings.json", Path("slow.sh"));
        // The timeout is far off: only the cancel can end the first run.
        QVERIFY(StartBackend({"--status-line-timeout-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(Path("pid-sleep")).size() > 0,
                                 TIMEOUT_MS);
        const auto pidOf = [this](const char* name) {
            QFile file(Path(name));
            return file.open(QIODevice::ReadOnly)
                       ? file.readAll().trimmed().toInt()
                       : 0;
        };
        const int shell = pidOf("pid-sh");
        const int sleeper = pidOf("pid-sleep");
        QVERIFY(shell > 1 && sleeper > 1);
        QVERIFY(::kill(sleeper, 0) == 0);
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "fast", TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(::kill(shell, 0) != 0 && errno == ESRCH,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(::kill(sleeper, 0) != 0 && errno == ESRCH,
                                 TIMEOUT_MS);
        for (const QJsonObject& event : Backend_.Of("claude.chat.s1.status")) {
            const QJsonArray rows =
                event.value("statusLine").toObject().value("rows").toArray();
            QVERIFY(rows.isEmpty() ||
                    rows.first().toArray().first().toObject().value("t") !=
                        "slow");
        }
    }

    // The managed settings of an organisation stand above the user's, and
    // `disableAllHooks` of the user's turns the user's line off.
    void TheManagedStatusLineStandsAboveTheUsersAndDisableAllHooks() {
        WriteStatusScript("user.sh", "echo user");
        WriteStatusScript("managed.sh", "echo managed");
        WriteStatusSetting("config/settings.json", Path("user.sh"));
        // The directory of the system exists; the file does not, yet.
        QVERIFY(QDir().mkpath(Path("managed")));
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "user", TIMEOUT_MS);
        WriteStatusSetting("managed/managed-settings.json", Path("managed.sh"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "managed", TIMEOUT_MS);
        // The user's `disableAllHooks`: the managed line still runs.
        WriteFile(
            Path("config/settings.json"),
            QJsonDocument(QJsonObject{{"disableAllHooks", true}}).toJson());
        QVERIFY(QFile::remove(Path("managed/managed-settings.json")));
        QTRY_VERIFY_WITH_TIMEOUT(StatusRows().isEmpty(), TIMEOUT_MS);
    }

    // A command of a project runs only where Claude Code trusts the
    // workspace; until then there is no status line at all, the user's own
    // command does not run either. The trust is read from ~/.claude.json
    // (here CLAUDE_CONFIG_DIR) and never written.
    void AProjectCommandRunsOnlyInATrustedWorkspace() {
        const QString project = Path("proj");
        QVERIFY(QDir().mkpath(project));
        WriteStatusScript("project.sh", "touch \"" + Path("project-ran") +
                                            "\"\necho project");
        WriteStatusScript("user.sh",
                          "touch \"" + Path("user-ran") + "\"\necho user");
        WriteStatusSetting("proj/.claude/settings.json", Path("project.sh"));
        WriteStatusSetting("config/settings.json", Path("user.sh"));
        const auto trust = [&](bool accepted) {
            WriteFile(
                Path("config/.claude.json"),
                QJsonDocument(
                    QJsonObject{
                        {"projects",
                         QJsonObject{
                             {project, QJsonObject{{"hasTrustDialogAccepted",
                                                    accepted}}}}}})
                    .toJson());
        };
        trust(false);
        const QByteArray before = [&] {
            QFile file(Path("config/.claude.json"));
            return file.open(QIODevice::ReadOnly) ? file.readAll()
                                                  : QByteArray();
        }();
        Agents({Entry("s1", "working", SID1, project)});
        Touch(SID1, "{}\n", project);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(!QFileInfo::exists(Path("project-ran")));
        {
            QFile file(Path("config/.claude.json"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), before);
        }

        trust(true);
        AnAssistantMessage(project);
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "project", TIMEOUT_MS);
        QVERIFY(QFileInfo::exists(Path("project-ran")));
        // The barrier is passed: the user's command never ran before it.
        QVERIFY(!QFileInfo::exists(Path("user-ran")));
    }

    // Without events, the command runs again every refreshInterval seconds.
    void TheRefreshIntervalRunsTheStatusLineAgain() {
        WriteStatusScript("tick.sh", "echo tick");
        WriteStatusSetting("config/settings.json", Path("tick.sh"), 1);
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(StatusRuns().size() >= 3, TIMEOUT_MS);
    }

    // The adapter that reads chats runs no `claude`: the limits come from a
    // second process of the adapter, with its own `claude` and no reads.
    void TheAdapterOfTheLimitsIsAnotherProcessWithClaude() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 1, TIMEOUT_MS);
        const QList<QJsonObject> readers = Starts();
        QCOMPARE(readers.size(), 1);
        const QJsonObject quota = QuotaStarts().first();
        QVERIFY(quota.value("pid").toInteger() !=
                readers.first().value("pid").toInteger());
        const QJsonObject environment = quota.value("env").toObject();
        QCOMPARE(environment.value("CLAUDE_CODE_EXECUTABLE").toString(),
                 Path("home/bin/claude"));
        // The environment of the backend, as `claude agents` has it: its PATH
        // and the variable that only a test sets.
        QCOMPARE(environment.value("PATH").toString(),
                 Path("home/bin") + ":/usr/bin:/bin");
        QCOMPARE(environment.value("ROOST_TEST_MARKER").toString(), "backend");
        QCOMPARE(environment.value("HOME").toString(), Path("home"));
        QCOMPARE(environment.value("CLAUDE_AGENT_ACP_PROTOCOL").toString(),
                 "v1");
        QVERIFY(quota.value("args").toArray().isEmpty());
        // Each adapter does its own work: the reader no session of the
        // limits, the other no read.
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("quota/status").size() == 1,
                                 TIMEOUT_MS);
        QCOMPARE(AcpRequests("session/new").size(), 0);
        QCOMPARE(AcpRequests("quota/status").size(), 0);
        QCOMPARE(QuotaRequests("_session/read").size(), 0);
        // The adapter that reads is as stripped as before.
        QVERIFY(!readers.first().value("env").toObject().contains(
            "ROOST_TEST_MARKER"));
    }

    // The adapter of the limits lives as long as the one that reads (no warm
    // chat here: it would keep the reader, and so the limits, alive).
    void StoppingTheReaderStopsTheAdapterOfTheLimits() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "600000", "--max-warm-chats", "0"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 1, TIMEOUT_MS);
        const qint64 reader = Starts().last().value("pid").toInteger();
        const qint64 quota = QuotaStarts().last().value("pid").toInteger();
        QVERIFY(Backend_.Close().contains("result"));
        for (const qint64 pid : {reader, quota}) {
            QVERIFY(QTest::qWaitFor(
                [&] { return ::kill(static_cast<pid_t>(pid), 0) != 0; },
                TIMEOUT_MS));
        }
    }

    // The limits of the adapter's `quota/status` are `rate_limits` of the
    // status line input, in the units of the doc, from the plan pool only.
    void TheLimitsOfTheAdapterAreRateLimitsOfTheStatusLine() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        const QJsonObject limits = LimitsOnStdin();
        QCOMPARE(
            limits.value("five_hour").toObject().value("resets_at").toInteger(),
            CLOCK + 7200);
        QCOMPARE(limits.value("seven_day")
                     .toObject()
                     .value("used_percentage")
                     .toDouble(),
                 41.2);
        QCOMPARE(limits.keys().size(), 2);
        // The service session: no transcript, no settings, no MCP, in the
        // home directory, no prompt.
        const QList<QJsonObject> made = QuotaRequests("session/new");
        QCOMPARE(made.size(), 1);
        const QJsonObject params = made.first().value("params").toObject();
        QCOMPARE(params.value("cwd").toString(), Path("home"));
        QVERIFY(params.value("mcpServers").toArray().isEmpty());
        const QJsonObject options = params.value("_meta")
                                        .toObject()
                                        .value("claudeCode")
                                        .toObject()
                                        .value("options")
                                        .toObject();
        QCOMPARE(options.value("persistSession"), false);
        QVERIFY(options.value("settingSources").toArray().isEmpty());
        QCOMPARE(options.value("strictMcpConfig"), true);
        // The barrier: `quota/status` follows `session/new` on the same pipe,
        // so a prompt would be in the log before it.
        QTRY_COMPARE_WITH_TIMEOUT(QuotaRequests("quota/status").size(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(QuotaRequests("session/prompt").size(), 0);
    }

    // No data, or an answer that fails, is no `rate_limits`.
    void NoQuotaDataIsNoRateLimits() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The barrier: the answer has come, and the command has run with
        // it.
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("quota/status").size() == 1,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!StatusRuns().isEmpty(), TIMEOUT_MS);
        AnAssistantMessage();
        QTRY_VERIFY_WITH_TIMEOUT(StatusRuns().size() >= 2, TIMEOUT_MS);
        QVERIFY(!StatusStdin().contains("rate_limits"));
    }

    // The recorded input of Claude Code's own status line (tests/fixtures/
    // claude_status_line): five_hour 3%, seven_day 25%, both after CLOCK.
    void WriteTurnLimitsFile() {
        QFile fixture(QStringLiteral(FIXTURES_DIR) +
                      "/claude_status_line/input_rate_limits.json");
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        WriteFile(Path("data/claude-limits/status-input.json"),
                  fixture.readAll());
    }

    // A login for which `quota/status` has no windows (`setup-token`): the
    // windows of the file that the status line relay writes are `rate_limits`.
    void TheWindowsOfTheStatusLineFileAreRateLimitsWhenQuotaHasNone() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        WriteTurnLimitsFile();
        // The run that puts 3.0 on stdin is in the log by then, so `runs`
        // below is final, not read mid-run.
        WriteStatusScript("limits.sh", "echo ok", true);
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 3.0, TIMEOUT_MS);
        QCOMPARE(LimitsOnStdin()
                     .value("seven_day")
                     .toObject()
                     .value("resets_at")
                     .toInteger(),
                 1798070400);
        const auto runs = StatusRuns().size();
        // The empty answer of `quota/status` is handled (the line is written
        // after SetLimits) and has changed nothing.
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("next question after an empty answer"), TIMEOUT_MS);
        QCOMPARE(FiveHourOnStdin(), 3.0);
        QCOMPARE(StatusRuns().size(), runs);
        QVERIFY(Backend_.LogHas("the plan windows come from Claude Code's"));
    }

    // A file over the limit is not a status line input: one Debug line, no
    // windows.
    void AStatusLineFileOverTheLimitIsNotRead() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        WriteFile(Path("data/claude-limits/status-input.json"),
                  QByteArray(1024 * 1024 + 1, ' '));
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.LogHas("bytes; not read"),
                                 TIMEOUT_MS);
        QVERIFY(!Backend_.LogHas("the plan windows come from Claude Code's"));
    }

    // The usage read stays the source when it works: its windows, not the
    // file's, once it has any.
    void TheWindowsOfQuotaBeatThoseOfTheStatusLineFile() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteTurnLimitsFile();
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        QCOMPARE(LimitsOnStdin()
                     .value("seven_day")
                     .toObject()
                     .value("used_percentage")
                     .toDouble(),
                 41.2);
        // The file is not the source, so nothing says that it is.
        QCOMPARE(Backend_.CountAtEnd("the plan windows come from Claude "
                                     "Code's"),
                 0);
    }

    // The wait doubles (QuotaBackoff in claude_status_line_test); here: no
    // limits, a new session each time, no `quota/status`.
    void AQuotaErrorIsNoRateLimitsAndIsTriedAgain() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}}, "error");
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-backoff-max-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("session/new").size() >= 3,
                                 TIMEOUT_MS);
        QCOMPARE(QuotaRequests("quota/status").size(), 0);
        // The command has run, so that its input says something.
        QTRY_VERIFY_WITH_TIMEOUT(!StatusStdin().isEmpty(), TIMEOUT_MS);
        QVERIFY(!StatusStdin().contains("rate_limits"));
    }

    // A plan pool whose meter has no usage (no window) is no failure: the
    // session stays, nothing is made again, and the question is asked at the
    // growing interval (here the maximum of the backoff: the poll is longer
    // than it, so the first wait is the maximum already).
    void APlanMeterWithNoUsageKeepsTheSession() {
        Quota(QJsonArray{PlanWithoutWindows()});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "600000", "--quota-backoff-max-ms", "50"}));
        QVERIFY(Backend_.Open().contains("result"));
        // Later requests are the barrier.
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("quota/status").size() >= 3,
                                 TIMEOUT_MS);
        QCOMPARE(QuotaRequests("session/new").size(), 1);
        QCOMPARE(QuotaRequests("session/close").size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!StatusStdin().isEmpty(), TIMEOUT_MS);
        QVERIFY(!StatusStdin().contains("rate_limits"));
        // Said once, with the reason, not at each question.
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("the `plan` pool has no usable meters") >= 1,
            TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("the `plan` pool has no usable meters"),
                 1);
    }

    // `pools: []` is what the adapter answers while it has no usage: an
    // account with no plan for good, a failed read for a while. The first
    // question follows at the normal interval (here 100 ms), then each wait is
    // twice the one before (QuotaBackoff), in the same session, and the line
    // in the log is one.
    void EmptyPoolListsAreAskedAtGrowingIntervals() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "100", "--quota-backoff-max-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The wait chosen after each empty answer is in the log: no clock.
        const QByteArray waits = "next question after an empty answer in ";
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.LinesWith(waits).size() >= 3,
                                 TIMEOUT_MS);
        const QList<QByteArray> lines = Backend_.LinesWith(waits);
        QVERIFY(lines.at(0).endsWith("in 100 ms"));
        QVERIFY(lines.at(1).endsWith("in 200 ms"));
        QVERIFY(lines.at(2).endsWith("in 400 ms"));
        QCOMPARE(QuotaRequests("session/new").size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Count("`pools` is empty") >= 1,
                                 TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("`pools` is empty"), 1);
        // The way out is named: the relay is off here.
        QVERIFY(
            Backend_.LogHas("Settings → Chat → Limits can take them from "
                            "Claude Code's status line"));
    }

    // With the relay on and no windows yet, the way out in the log is the
    // status line, not Settings.
    void TheLogSaysTheWindowsComeFromTheStatusLineWhenTheRelayIsOn() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        // The relay goes on before the first question of the quota.
        QCOMPARE(Backend_
                     .Run("claude.chat.limitsRelay",
                          QJsonObject{{"action", "install"}})
                     .value("result")
                     .toObject()
                     .value("state")
                     .toString(),
                 QString("on"));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("the windows come from Claude Code's status line"),
            TIMEOUT_MS);
        QVERIFY(!Backend_.LogHas("Settings → Chat → Limits can take them"));
    }

    // An answer with windows ends the run of empty ones: the next empty one
    // is asked at the normal interval again.
    void AnAnswerWithWindowsStartsTheGrowingOver() {
        QJsonObject empty{{"empty", true}};
        Quota(QJsonArray{empty, empty, empty, empty, Step(Pools(23.5, 41.2)),
                         empty});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "100", "--quota-backoff-max-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The wait chosen after each empty answer is in the log: no clock.
        const QByteArray waits = "next question after an empty answer in ";
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.LinesWith(waits).size() >= 5,
                                 TIMEOUT_MS);
        const QList<QByteArray> lines = Backend_.LinesWith(waits);
        // Four empty answers: 100, 200, 400, 800 ms. The fifth answer has
        // windows; the empty one after it waits 100 ms again, not the 1600 ms
        // that the four before it would have grown to.
        QVERIFY(lines.at(3).endsWith("in 800 ms"));
        QVERIFY(lines.at(4).endsWith("in 100 ms"));
    }

    // The adapter that advertises no `quota`: one line says so.
    void AnAdapterWithNoQuotaCapabilityIsSaidOnce() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}}, {},
              QJsonObject{{"noCapability", true}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "50"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.Count("does not advertise `quota`"),
                                  1, TIMEOUT_MS);
        QCOMPARE(QuotaRequests("quota/status").size(), 0);
    }

    // The first failure is in the log with its error, and only the first. The
    // error is one that roost sees: an adapter that does not know the method
    // answers "Method not found" (the SDK's, as the fake does for any method
    // it has not heard of); the adapter itself catches a failed read of the
    // usage and answers a snapshot (dist/quota-status.js, readUsage).
    void TheFirstQuotaFailureIsInTheLogWithItsError() {
        Quota(QJsonArray{QJsonObject{
            {"error",
             QJsonObject{{"code", -32601}, {"message", "Method not found"}}}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-backoff-max-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("quota/status").size() >= 3,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("the first failure: Method not found") >= 1,
            TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("the first failure: Method not found"), 1);
        QCOMPARE(Backend_.Count("the first failure"), 1);
    }

    // An error with a code and no message keeps the code in the line.
    void AQuotaErrorWithNoMessageKeepsItsCodeInTheLog() {
        Quota(
            QJsonArray{QJsonObject{{"error", QJsonObject{{"code", -32603}}}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("the first failure: error code -32603"),
            TIMEOUT_MS);
    }

    // The lines of the log come again with a new process of the adapter.
    void TheQuotaLinesComeAgainAfterTheAdapterRestarts() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-backoff-max-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Count("`pools` is empty") == 1,
                                 TIMEOUT_MS);
        QCOMPARE(QuotaStarts().size(), 1);
        QCOMPARE(::kill(static_cast<pid_t>(
                            QuotaStarts().first().value("pid").toInteger()),
                        SIGKILL),
                 0);
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Count("`pools` is empty") >= 2,
                                 TIMEOUT_MS);
        QCOMPARE(QuotaStarts().size(), 2);
        QCOMPARE(Backend_.CountAtEnd("`pools` is empty"), 2);
    }

    // The reader of the limits gives up (no `sessionRead`, a crash before the
    // answer): the log says why, not only the failures of a request.
    void AnAdapterThatCannotReadSessionsIsInTheLog() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}}, {},
              QJsonObject{{"mode", "unsupported"}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "50"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("claude-quota: the first failure: Claude ACP "
                           "adapter") >= 1,
            TIMEOUT_MS);
        QVERIFY(Backend_.LogHas("cannot read sessions"));
    }

    void AnAdapterThatDiesBeforeItAnswersIsInTheLog() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}}, {},
              QJsonObject{{"mode", "exit"}, {"stderr", "adapter went away"}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-backoff-max-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("claude-quota: the first failure: adapter went "
                            "away"),
            TIMEOUT_MS);
    }

    // The first process dies before it answers, the second one fails a request:
    // its own first failure is in the log too, not lost to the flag of the
    // first.
    void TheFirstFailureOfTheNextProcessIsInTheLog() {
        Quota(QJsonArray{QJsonObject{
                  {"error", QJsonObject{{"code", -32601},
                                        {"message", "Method not found"}}}}},
              {},
              QJsonObject{{"modes", QJsonArray{"exit", "ok"}},
                          {"stderr", "adapter went away"}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-backoff-max-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("claude-quota: the first failure: Method not "
                            "found"),
            TIMEOUT_MS);
        QVERIFY(
            Backend_.LogHas("claude-quota: the first failure: adapter "
                            "went away"));
        QVERIFY(QuotaStarts().size() >= 2);
    }

    // An `initialize` that gets no answer kills the process, and the reader
    // gives up only after three of them: the first one is in the log at once.
    // The timeout also bounds the start of the healthy second process (spawn
    // plus `initialize`), so it is not a speed estimate: it is the 10 s limit,
    // and the silent first process is what the test waits for.
    void ASilentInitializeOfTheFirstProcessIsInTheLog() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"modes", QJsonArray{"hang", "ok"}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "50", "--quota-backoff-max-ms",
                              "100", "--acp-timeout-ms", "10000"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The second process answers: the reader never gave up.
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, 2 * TIMEOUT_MS);
        QVERIFY(
            Backend_.LogHas("claude-quota: the first failure: Claude ACP "
                            "adapter did not answer in 10 s"));
        QCOMPARE(Backend_.Count("claude-quota: the first failure"), 1);
    }

    // An error with no message (an empty one too) keeps its code.
    void AQuotaErrorWithAnEmptyMessageKeepsItsCodeInTheLog() {
        Quota(QJsonArray{QJsonObject{
            {"error", QJsonObject{{"code", -32603}, {"message", ""}}}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("the first failure: error code -32603"),
            TIMEOUT_MS);
    }

    // `claude` is looked up at each start of the adapter, not once when the
    // backend starts.
    void AClaudeThatAppearsLaterIsUsedForTheLimits() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(
            QFile::rename(Path("home/bin/claude"), Path("home/claude.away")));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        // Any answer says that the backend is built, with no `claude` yet.
        QVERIFY(!Backend_.Close().isEmpty());
        QVERIFY(
            QFile::rename(Path("home/claude.away"), Path("home/bin/claude")));
        // Until the first listing with the `claude` that is there now.
        QTRY_VERIFY_WITH_TIMEOUT(Backend_.Open().contains("result"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
    }

    // The adapter of the limits that dies by itself is started again.
    void TheAdapterOfTheLimitsIsStartedAgainAfterItDied() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "100", "--quota-backoff-max-ms", "200"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(!QuotaRequests("quota/status").isEmpty(),
                                 TIMEOUT_MS);
        QCOMPARE(QuotaStarts().size(), 1);
        QCOMPARE(::kill(static_cast<pid_t>(
                            QuotaStarts().first().value("pid").toInteger()),
                        SIGKILL),
                 0);
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 2, TIMEOUT_MS);
        // The new process made its own session and asked again.
        QTRY_COMPARE_WITH_TIMEOUT(QuotaRequests("session/new").size(), 2,
                                  TIMEOUT_MS);
    }

    // A `session/new` that never answers: the adapter (and the `claude` it
    // may be making) is stopped and started again, and no second `session/new`
    // goes to a process that has one open.
    void AHangingNewSessionRestartsTheAdapterAndIsNeverAskedTwice() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"hangNew", true}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "50", "--quota-backoff-max-ms",
                              "100", "--quota-request-timeout-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(QuotaStarts().size() >= 3, TIMEOUT_MS);
        // The adapter is stopped without a word otherwise: one line for each
        // process whose `session/new` got no answer.
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("claude-quota: the first failure: no answer in "
                           "100 ms") >= 2,
            TIMEOUT_MS);
        // The requests are read first: a start is logged before its request.
        const qsizetype made = QuotaRequests("session/new").size();
        QVERIFY(made <= QuotaStarts().size());
        const qint64 first = QuotaStarts().first().value("pid").toInteger();
        QVERIFY(QTest::qWaitFor([&] { return !Alive(first); }, TIMEOUT_MS));
    }

    // `quota/status` that never answers: no limits, the session is closed and
    // made again, and the answer that comes late is not taken.
    void AHangingQuotaStatusIsNoLimitsAndTheSessionStartsOver() {
        QJsonObject late = Step(Pools(11, 22));
        late.insert("waitForNext", true);
        Quota(QJsonArray{late, Step(Pools(33, 44))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "50", "--quota-request-timeout-ms", "200"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 33, TIMEOUT_MS);
        QStringList order;
        for (const QJsonObject& line :
             ReadLines(Control("quota-requests.ndjson"))) {
            const QString method = line.value("method").toString();
            if (method != "initialize") {
                order.append(method);
            }
        }
        QCOMPARE(order.mid(0, 5),
                 (QStringList{"session/new", "quota/status", "session/close",
                              "session/new", "quota/status"}));
    }

    // An adapter that does not advertise `quota` is asked nothing, and is
    // stopped, not left idle.
    void AnAdapterWithoutTheQuotaCapabilityIsAskedNothing() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"noCapability", true}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "50"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 1, TIMEOUT_MS);
        // The barrier: the poll that would have asked is the one that stops
        // the adapter.
        const qint64 pid = QuotaStarts().first().value("pid").toInteger();
        QVERIFY(QTest::qWaitFor([&] { return !Alive(pid); }, TIMEOUT_MS));
        QCOMPARE(QuotaRequests("session/new").size(), 0);
        QCOMPARE(QuotaRequests("quota/status").size(), 0);
        // Not started again for this run of the reader (a restart waits
        // 50 ms at most here).
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(QuotaStarts().size(), 1);
    }

    // The bar under the input shows the limits: they are asked with no
    // `statusLine` setting too, and are `status.limits` of the chat.
    void TheLimitsAreInTheStatusWithNoStatusLine() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(LastStatusObject().contains("limits"),
                                 TIMEOUT_MS);
        const QJsonObject limits =
            LastStatusObject().value("limits").toObject();
        QCOMPARE(
            limits,
            (QJsonObject{{"fiveHour", QJsonObject{{"usedPercentage", 23.5},
                                                  {"resetsAt", CLOCK + 7200}}},
                         {"sevenDay", limits.value("sevenDay")}}));
        QCOMPARE(limits.value("sevenDay").toObject().value("usedPercentage"),
                 41.2);
        QVERIFY(Alive(QuotaStarts().first().value("pid").toInteger()));
    }

    // A switch of the chat is a close and an open: the adapter of the limits
    // stays for it, and so does its `claude`.
    void ACloseAndAnOpenInARowKeepTheAdapterOfTheLimits() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        QVERIFY(StartBackend({"--quota-poll-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(!QuotaRequests("quota/status").isEmpty(),
                                 TIMEOUT_MS);
        const qint64 pid = QuotaStarts().first().value("pid").toInteger();
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(Backend_.Open().contains("result"));
        // Two more questions after the reopen: a second process would have
        // logged its start by then.
        const qsizetype asked = QuotaRequests("quota/status").size();
        QTRY_VERIFY_WITH_TIMEOUT(
            QuotaRequests("quota/status").size() >= asked + 2, TIMEOUT_MS);
        QCOMPARE(QuotaStarts().size(), 1);
        QVERIFY(Alive(pid));
    }

    // The wait after empty answers goes on in the process that comes after
    // the release.
    void TheBackoffOfEmptyAnswersOutlivesTheRelease() {
        Quota(QJsonArray{QJsonObject{{"empty", true}}});
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "600000", "--quota-linger-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QByteArray waits = "next question after an empty answer in ";
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.LinesWith(waits).size(), 1,
                                  TIMEOUT_MS);
        const qint64 pid = QuotaStarts().first().value("pid").toInteger();
        QVERIFY(Backend_.Close().contains("result"));
        QVERIFY(QTest::qWaitFor([&] { return !Alive(pid); }, TIMEOUT_MS));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.LinesWith(waits).size(), 2,
                                  TIMEOUT_MS);
        QVERIFY(Backend_.LinesWith(waits).at(1).endsWith("in 1200000 ms"));
    }

    // With no open chat no limits are asked: the adapter of the limits goes
    // a delay after the last close, and the next open shows what it said last.
    void TheAdapterOfTheLimitsGoesWithTheLastOpenChat() {
        // The adapter that comes after the reopen is never answered: what the
        // status line gets then is what was kept.
        Quota(QJsonArray{Step(Pools(23.5, 41.2)), QJsonObject{{"hang", true}}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(
            StartBackend({"--quota-poll-ms", "100", "--quota-linger-ms", "1"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        const qint64 pid = QuotaStarts().first().value("pid").toInteger();
        QVERIFY(Backend_.Close().contains("result"));
        // A process that is gone asks nothing: the barrier.
        QVERIFY(QTest::qWaitFor([&] { return !Alive(pid); }, TIMEOUT_MS));
        QCOMPARE(QuotaStarts().size(), 1);
        QVERIFY(Alive(Starts().first().value("pid").toInteger()));
        QVERIFY(QFile::remove(Path("status-stdin.json")));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 2, TIMEOUT_MS);
    }

    // A reader that crashes by itself does not make the adapter of the limits
    // start at once with it each time: the backoff stays (here: an hour).
    void ACrashOfTheReaderKeepsTheBackoffOfTheLimits() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        Script(SID1, QJsonArray{Play("plain_turn.updates.ndjson"),
                                QJsonObject{{"crash", true}},
                                Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend({"--quota-poll-ms", "3600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 1, TIMEOUT_MS);
        const qint64 pid = QuotaStarts().first().value("pid").toInteger();
        // The next read of the chat crashes the reader; it is started again
        // and reads. The adapter of the limits went with the crashed one.
        AnAssistantMessage();
        QTRY_COMPARE_WITH_TIMEOUT(Starts().size(), 2, TIMEOUT_MS);
        QVERIFY(QTest::qWaitFor([&] { return !Alive(pid); }, TIMEOUT_MS));
        // The barrier: the new reader has read, after its `initialize`.
        QTRY_VERIFY_WITH_TIMEOUT(Reads() >= 3, TIMEOUT_MS);
        QVERIFY(Backend_.Close().contains("result"));
        QCOMPARE(QuotaStarts().size(), 1);
    }

    // A window that has reset leaves the input at its `resets_at`, with no
    // wait for the poll (an hour away).
    void AWindowThatExpiresRunsTheStatusLineAgain() {
        // five_hour resets 1 s after the clock, seven_day 10 s.
        Quota(QJsonArray{Step(Pools(23.5, 41.2, 1))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        // No listing either: it feeds the status line too.
        QVERIFY(StartBackend(
            {"--quota-poll-ms", "3600000", "--poll-ms", "3600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        SetClock(CLOCK + 1);
        QTRY_VERIFY_WITH_TIMEOUT(
            [this] {
                const QJsonObject limits = LimitsOnStdin();
                return limits.contains("seven_day") &&
                       !limits.contains("five_hour");
            }(),
            TIMEOUT_MS);
        QCOMPARE(QuotaRequests("quota/status").size(), 1);
    }

    // A window that resets in a month is waited for in steps of a day: a
    // QTimer takes at most 24 days, and says so in the log if it is asked more.
    void AWindowFarAwayDoesNotMakeAnOversizedTimer() {
        // five_hour in 40 days, seven_day in 400.
        Quota(QJsonArray{Step(Pools(23.5, 41.2, 40 * 86400))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "3600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        QVERIFY(!Backend_.LogHas("QTimer"));
        QVERIFY(!Backend_.LogHas("Timer"));
    }

    // The two adapters have their own prefix in the log.
    void TheAdapterOfTheLimitsLogsUnderItsOwnPrefix() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"stderr", "marker line"}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("claude-acp quota: marker line"), TIMEOUT_MS);
        QVERIFY(!Backend_.LogHas("claude-acp: marker line"));
        // At Info (`<6>`): roostd passes Debug lines only on QT_LOGGING_RULES,
        // and this one holds the adapter's reason for an empty answer.
        QVERIFY(Backend_.LogHas("<6>claude-acp quota: marker line"));
    }

    // Each distinct line once, at most 64 per process: then one line says so,
    // and the lines after it (the repeated ones too) are not logged.
    void TheStderrOfTheLimitsIsLoggedUpToACap() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"stderrLines", 70}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("further stderr lines of this process are not "
                           "logged") >= 1,
            TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("further stderr lines of this process "
                                     "are not logged"),
                 1);
        QCOMPARE(Backend_.Count("claude-acp quota: distinct line 0\n"), 1);
        QCOMPARE(Backend_.Count("claude-acp quota: distinct line 63\n"), 1);
        QCOMPARE(Backend_.Count("claude-acp quota: distinct line 64\n"), 0);
        QCOMPARE(Backend_.Count("claude-acp quota: distinct line"), 64);
    }

    // The same lines again, below the cap: each is logged once.
    void ARepeatedLineOfStderrIsLoggedOnce() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"stderrLines", 3}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Count("claude-acp quota: distinct line 2\n") >= 1,
            TIMEOUT_MS);
        // The adapter wrote them in one go, twice; the answer to the next
        // request comes after it, so the repeats are read by now.
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 23.5, TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("claude-acp quota: distinct line"), 3);
    }

    // A line with no end that grows past what is held is cut there and logged
    // short, a piece at a time; what follows it is read on.
    void ALongLineOfStderrIsLoggedShortAndTheBufferStaysBounded() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"stderrLong", 8 * 64 * 1024}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("claude-acp quota: long-end\n"), TIMEOUT_MS);
        // 512 KiB with no newline is several pieces, each a line of its own and
        // short; the exact size of a piece is not assumed.
        const QList<QByteArray> lines =
            Backend_.LinesWith("claude-acp quota: block ");
        QVERIFY(lines.size() >= 2);
        QVERIFY(lines.size() <= 8);
        for (const QByteArray& line : lines) {
            QVERIFY(line.size() < 2200);
            QVERIFY(line.trimmed().endsWith("\xe2\x80\xa6"));
        }
        QVERIFY(lines.first().contains("block 0 "));
        QVERIFY(!lines.at(1).contains("block 0 "));
    }

    // A line that comes in two writes is one line of the log.
    void ALineOfStderrThatComesInTwoPartsIsLoggedWhole() {
        Quota(QJsonArray{Step(Pools(23.5, 41.2))}, {},
              QJsonObject{{"stderrSplit", "half"}});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.LogHas("claude-acp quota: half-end\n"), TIMEOUT_MS);
        QCOMPARE(Backend_.CountAtEnd("claude-acp quota: half"), 1);
    }

    // The poll reads again, and a window that moved is seen.
    void ThePollReadsTheLimitsAgain() {
        Quota(QJsonArray{Step(Pools(10, 20)), Step(Pools(30, 40))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "100"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 30, TIMEOUT_MS);
        // One service session, however many reads.
        QCOMPARE(QuotaRequests("session/new").size(), 1);
    }

    // The adapter's own push is taken at once (the poll is an hour away).
    void AQuotaStatusUpdateChangesTheLimits() {
        Quota(QJsonArray{Step(Pools(10, 20), Pools(55, 66))});
        WriteStatusScript("limits.sh", "echo ok");
        WriteStatusSetting("config/settings.json", Path("limits.sh"));
        QVERIFY(StartBackend({"--quota-poll-ms", "3600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(FiveHourOnStdin(), 55, TIMEOUT_MS);
        QCOMPARE(QuotaRequests("quota/status").size(), 1);
    }

    // The names after `/`: the skills of the transcript, then the commands of
    // the adapter (the MCP prompts left out, a name the skills have once), then
    // the ones that the adapter hides and the TUI runs.
    void TheCommandsAreTheSkillsTheAdapterAndTheHiddenOnes() {
        const QStringList skills{"my-skill", "tool:helper", "bundled-skill",
                                 "context",  "bare-skill",  "long-skill"};
        const QStringList hidden{"clear", "color",          "doctor",
                                 "focus", "reload-plugins", "fast"};
        Touch(SID1, QString::fromUtf8(SkillListings(0, 1)));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        // The adapter starts with the open: its commands come before the first
        // ask or after it.
        const QStringList all = skills + QStringList{"compact", "mcp"} + hidden;
        QTRY_COMPARE_WITH_TIMEOUT(CommandNames(), all, TIMEOUT_MS);
        QCOMPARE(QuotaRequests("session/new").size(), 1);
        QCOMPARE(QuotaRequests("session/prompt").size(), 0);
        // The skill of the transcript has the name of a command of the
        // adapter: it wins, and the name is once in the list.
        QCOMPARE(CommandNamed("context").value("description").toString(),
                 "A skill that has the name of a command of Claude Code");
        const QJsonObject compact = CommandNamed("compact");
        QCOMPARE(compact.value("hint").toString(), "<instructions>");
        QVERIFY(!compact.value("description").toString().isEmpty());
        QVERIFY(!CommandNamed("context").contains("hint"));
        QCOMPARE(CommandNamed("tool:helper").value("description").toString(),
                 "A skill of the plugin `tool`");
        QCOMPARE(CommandNamed("bare-skill").value("description").toString(),
                 "");
        // A long description is cut to its first line, short enough.
        const QString longText =
            CommandNamed("long-skill").value("description").toString();
        QVERIFY(longText.startsWith("Use when the person asks"));
        QVERIFY(longText.endsWith(QChar(0x2026)));
        QVERIFY(longText.size() <= 200);
        QVERIFY(!longText.contains("second line"));
    }

    // The first listing of a session is whole, a later one adds its skills, an
    // initial one (after a compaction) replaces them.
    void ALaterSkillListingAddsAndAnInitialOneReplaces() {
        Touch(SID1, QString::fromUtf8(SkillListings(0, 1)));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(CommandNames().contains("my-skill"));
        Touch(SID1, QString::fromUtf8(SkillListings(1, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(CommandNames().contains("new-skill"),
                                 TIMEOUT_MS);
        QCOMPARE(CommandNamed("my-skill").value("description").toString(),
                 "The same skill, described again");
        QVERIFY(CommandNames().contains("bundled-skill"));
        Touch(SID1, QString::fromUtf8(SkillListings(2, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(CommandNames().contains("fresh-skill"),
                                 TIMEOUT_MS);
        QVERIFY(!CommandNames().contains("my-skill"));
        QVERIFY(!CommandNames().contains("new-skill"));
        QVERIFY(!CommandNames().contains("bundled-skill"));
    }

    // Before its first turn a session has no listing: the last one that a
    // session of the same folder had is used, and one of another folder is not.
    void ASessionWithNoListingTakesTheOneOfItsFolder() {
        const QString sid3 = "33333333-3333-4333-8333-333333333333";
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2),
                Entry("s3", "working", sid3, "/work/p2")});
        Script(SID2, QJsonArray{Play("plain_turn.updates.ndjson")});
        Script(sid3, QJsonArray{Play("plain_turn.updates.ndjson")});
        Touch(SID1, QString::fromUtf8(SkillListings(0, 1)));
        Touch(SID2);
        Touch(sid3, "{}\n", "/work/p2");
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open("s1").contains("result"));
        QVERIFY(Backend_.Open("s2").contains("result"));
        QVERIFY(Backend_.Open("s3").contains("result"));
        QVERIFY(CommandNames("s2").contains("my-skill"));
        QVERIFY(CommandNames("s2").contains("tool:helper"));
        QVERIFY(!CommandNames("s3").contains("my-skill"));
        QVERIFY(CommandNames("s3").contains("clear"));
        // Its own listing, once it has one, is the one that counts.
        Touch(SID2, QString::fromUtf8(SkillListings(2, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(CommandNames("s2").contains("fresh-skill"),
                                 TIMEOUT_MS);
        QVERIFY(!CommandNames("s2").contains("my-skill"));
        QVERIFY(CommandNames("s1").contains("my-skill"));
    }

    // The adapter of the commands of Claude Code runs and gives none (it has no
    // `quota` capability, so it is stopped before it makes a session): the
    // answer has the skills and the hidden commands, and is no error.
    void WithNoCommandsOfTheAdapterTheAnswerHasTheRest() {
        Quota({}, {}, QJsonObject{{"noCapability", true}});
        Touch(SID1, QString::fromUtf8(SkillListings(0, 1)));
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QStringList expected{
            "my-skill",   "tool:helper", "bundled-skill",  "context",
            "bare-skill", "long-skill",  "clear",          "color",
            "doctor",     "focus",       "reload-plugins", "fast"};
        QCOMPARE(CommandNames(), expected);
        // The barrier: the adapter has started, answered `initialize` and been
        // stopped for its missing capability; it made no session.
        QTRY_COMPARE_WITH_TIMEOUT(QuotaStarts().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(QuotaRequests("initialize").size() == 1,
                                 TIMEOUT_MS);
        QCOMPARE(CommandNames(), expected);
        QCOMPARE(QuotaRequests("session/new").size(), 0);
    }

    // One second adapter gives both the commands and the limits: it stays
    // while the chat is open, with no `statusLine` setting.
    void TheAdapterOfTheCommandsStaysForTheLimits() {
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        CommandNames();
        QTRY_VERIFY_WITH_TIMEOUT(CommandNames().contains("compact"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(QuotaRequests("quota/status").size(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(QuotaStarts().size(), 1);
        QVERIFY(Alive(QuotaStarts().first().value("pid").toInteger()));
    }

    // The record names its skills: a line of a description that starts with
    // "- " and is not among them is no skill; one named with no line stays.
    void OnlyTheNamedSkillsOfAListingAreCommands() {
        Touch(SID1,
              "{\"type\":\"attachment\",\"isSidechain\":false,\"attachment\":"
              "{\"type\":\"skill_listing\",\"isInitial\":true,\"content\":"
              "\"- real: A skill\\n- Note: something\\n  - nested: no\","
              "\"names\":[\"real\",\"undescribed\"]}}\n");
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        const QStringList names = CommandNames();
        QVERIFY(names.contains("real"));
        QVERIFY(names.contains("undescribed"));
        QVERIFY(!names.contains("Note"));
        QVERIFY(!names.contains("nested"));
        QCOMPARE(CommandNamed("real").value("description").toString(),
                 "A skill");
    }

    // A listing of a sidechain (a sub-agent) is not the chat's.
    void ASidechainSkillListingIsSkipped() {
        Touch(SID1,
              "{\"type\":\"attachment\",\"isSidechain\":true,\"attachment\":"
              "{\"type\":\"skill_listing\",\"isInitial\":true,\"content\":"
              "\"- side-skill: x\",\"names\":[\"side-skill\"]}}\n");
        QVERIFY(StartBackend({"--quota-poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(!CommandNames().contains("side-skill"));
    }

    // The session is one that a chat has open.
    void TheCommandsOfAChatThatIsNotOpenAreAnError() {
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Run("claude.chat.commands", Backend::Session("s1"))
                    .contains("error"));
        QVERIFY(Backend_.Run("claude.chat.commands", Backend::Session("nope"))
                    .contains("error"));
        QVERIFY(Backend_.Run("claude.chat.commands", QJsonObject{})
                    .contains("error"));
    }

    // The width of the chat column in characters is COLUMNS of the command.
    void TheColumnsOfTheChatAreCOLUMNSOfTheStatusLine() {
        WriteStatusScript("cols.sh", "echo $COLUMNS");
        WriteStatusSetting("config/settings.json", Path("cols.sh"));
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "80", TIMEOUT_MS);
        const QJsonObject answer =
            Backend_.Run("claude.chat.columns",
                         QJsonObject{{"session", "s1"}, {"columns", 47}});
        QVERIFY2(answer.contains("result"),
                 qPrintable(QString::fromUtf8(QJsonDocument(answer).toJson())));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "47", TIMEOUT_MS);
        QVERIFY(Backend_
                    .Run("claude.chat.columns",
                         QJsonObject{{"session", "s1"}, {"columns", -1}})
                    .contains("error"));
        QVERIFY(Backend_
                    .Run("claude.chat.columns",
                         QJsonObject{{"session", "nope"}, {"columns", 50}})
                    .contains("error"));
    }

    // A window with the status line off (the default) gives no width: the
    // command of the person is not run. `columns: 0` turns it off again.
    void TheStatusLineRunsOnlyForAWindowThatGivesItsWidth() {
        Agents({Entry("s1", "working", SID1), Entry("s2", "working", SID2)});
        WriteStatusScript("cols.sh", "echo $COLUMNS", true);
        WriteStatusSetting("config/settings.json", Path("cols.sh"));
        AnAssistantMessage();
        QVERIFY(StartBackend());
        QVERIFY(Backend_.OpenWithNoStatusLine().contains("result"));
        // The barrier: the line of a chat opened later, with a width, has run;
        // a run for s1 would have been started before it.
        QVERIFY(Backend_.Open("s2").contains("result"));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.chat.s2.status").isEmpty() &&
                Backend_.Of("claude.chat.s2.status")
                    .last()
                    .contains("statusLine"),
            TIMEOUT_MS);
        QCOMPARE(StatusRuns(), QStringList{"80"});
        const auto columns = [this](int width) {
            return Backend_
                .Run("claude.chat.columns",
                     QJsonObject{{"session", "s1"}, {"columns", width}})
                .contains("result");
        };
        QVERIFY(columns(60));
        QTRY_COMPARE_WITH_TIMEOUT(StatusText(), "60", TIMEOUT_MS);
        QVERIFY(columns(0));
        QTRY_VERIFY_WITH_TIMEOUT(StatusRows().isEmpty(), TIMEOUT_MS);
        const QStringList runs = StatusRuns();
        // A turn of s1 after the switch off, seen in its status; then a turn
        // of s2: its line runs after the debounce, so a run for s1 would have
        // been started before it.
        AnAssistantMessageOf(SID1, "claude-sonnet-5");
        QTRY_COMPARE_WITH_TIMEOUT(
            Backend_.Of("claude.chat.s1.status").last().value("model"),
            QJsonValue("claude-sonnet-5"), TIMEOUT_MS);
        AnAssistantMessageOf(SID2, "claude-sonnet-5");
        QTRY_VERIFY_WITH_TIMEOUT(StatusRuns().size() > runs.size(), TIMEOUT_MS);
        QCOMPARE(StatusRuns(), runs + QStringList{"80"});
    }

    // While the session is blocked, a write to its transcript asks for a
    // listing at once: the person has answered, or the agent went on.
    void ABlockedSessionPollsWhenItsTranscriptChanges() {
        Touch(SID1);
        Agents({Entry("s1", "needs_input", SID1)});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        QVERIFY(Backend_.Open().contains("result"));
        const qsizetype runs = AgentsRuns();
        Agents({Entry("s1", "working", SID1)});
        Touch(SID1, "{}\n");
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.LastStatus(), "working", TIMEOUT_MS);
        QVERIFY(AgentsRuns() > runs);
    }

    // `status: waiting` is an open dialog even where `waitingFor` is not
    // given: no send, and the panel is told.
    void AWaitingStatusIsADialogToo() {
        Agents({Entry("s1", "needs_input", SID1, "/work/p1", {}, "waiting")});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        const QJsonObject status = Backend_.Open()
                                       .value("result")
                                       .toObject()
                                       .value("status")
                                       .toObject();
        QCOMPARE(status.value("state").toString(), "blocked");
        QCOMPARE(status.value("detail").toString(), "dialog open");
        const QJsonObject refused = Backend_.Run(
            "claude.chat.send", QJsonObject{{"session", "s1"}, {"text", "hi"}});
        QCOMPARE(refused.value("error").toObject().value("message").toString(),
                 "A dialog is open in the terminal");
        QVERIFY(Backend_.Sends.isEmpty());
    }

    // A poll that started while a dialog was open, and ends after a send has
    // listed the session without it, does not bring the dialog back.
    void AnOlderListingDoesNotOverwriteANewerOne() {
        Agents({Entry("s1", "needs_input", SID1, "/work/p1",
                      "permission prompt")});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        // The next poll takes the dialog as its listing and holds it.
        WriteFile(Path("agents.hold.once"), "");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(Path("agents.held")),
                                 TIMEOUT_MS);
        Agents({Entry("s1", "idle", SID1)});
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        QTRY_COMPARE_WITH_TIMEOUT(Backend_.LastStatus(), "idle", TIMEOUT_MS);
        QVERIFY(QFile::remove(Path("agents.held")));
        // The poll after the held one starts only after the held one is
        // applied or dropped.
        const qsizetype runs = AgentsRuns();
        QTRY_VERIFY_WITH_TIMEOUT(AgentsRuns() > runs, TIMEOUT_MS);
        for (const QJsonObject& status : Backend_.Of("claude.chat.s1.status")) {
            QCOMPARE(status.value("state").toString(), "idle");
        }
    }

    // `waitingFor` in the listing is a wait as much as `blocked` is.
    void AWaitingForIsABlockedSession() {
        Agents({Entry("s1", "working", SID1, "/work/p1", "permission prompt")});
        QVERIFY(StartBackend({"--poll-ms", "600000"}));
        const QJsonObject status = Backend_.Open()
                                       .value("result")
                                       .toObject()
                                       .value("status")
                                       .toObject();
        QCOMPARE(status.value("state").toString(), "blocked");
        QCOMPARE(status.value("detail").toString(), "permission prompt");
        const QJsonObject sent = Backend_.Run(
            "claude.chat.send", QJsonObject{{"session", "s1"}, {"text", "hi"}});
        QCOMPARE(sent.value("error").toObject().value("message").toString(),
                 "Claude asks for permission in the terminal");
        const QJsonObject interrupted = Backend_.Run(
            "claude.chat.interrupt", QJsonObject{{"session", "s1"}});
        QCOMPARE(
            interrupted.value("error").toObject().value("message").toString(),
            "nothing to interrupt");
        QVERIFY(Backend_.Sends.isEmpty());
    }

    void InterruptNeedsAWorkingSession() {
        Agents({Entry("s1", "idle", SID1)});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        const QJsonObject refused = Backend_.Run(
            "claude.chat.interrupt", QJsonObject{{"session", "s1"}});
        QCOMPARE(refused.value("error").toObject().value("message").toString(),
                 "nothing to interrupt");
        QVERIFY(Backend_.Sends.isEmpty());
    }

    // roostd refuses a cold session: for the panel nothing is there to stop.
    void AColdSessionHasNothingToInterrupt() {
        Backend_.SendError = QJsonObject{{"code", -32603},
                                         {"message", "session is not running"}};
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        const QJsonObject refused = Backend_.Run(
            "claude.chat.interrupt", QJsonObject{{"session", "s1"}});
        QCOMPARE(refused.value("error").toObject().value("message").toString(),
                 "nothing to interrupt");
        QCOMPARE(Backend_.Sends.size(), 1);
        // No Esc went, so there is no pause: asked again, it is asked again.
        const QJsonObject again = Backend_.Run("claude.chat.interrupt",
                                               QJsonObject{{"session", "s1"}});
        QCOMPARE(again.value("error").toObject().value("message").toString(),
                 "nothing to interrupt");
        QCOMPARE(Backend_.Sends.size(), 2);
    }

    // The adapter gets what the contract lists and nothing else.
    void TheAdapterEnvironmentIsStripped() {
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        const QList<QJsonObject> starts = Starts();
        QCOMPARE(starts.size(), 1);
        QJsonObject environment = starts.first().value("env").toObject();
        // Added by the system to every process, not by the backend.
        environment.remove("__CF_USER_TEXT_ENCODING");
        QStringList keys = environment.keys();
        keys.sort();
        QCOMPARE(keys, (QStringList{"CLAUDE_AGENT_ACP_PROTOCOL",
                                    "CLAUDE_CODE_EXECUTABLE",
                                    "CLAUDE_CONFIG_DIR", "HOME", "PATH"}));
        QCOMPARE(environment.value("PATH").toString(), "/usr/bin:/bin");
        QCOMPARE(environment.value("CLAUDE_AGENT_ACP_PROTOCOL").toString(),
                 "v1");
        QCOMPARE(environment.value("HOME").toString(), Path("home"));
        QCOMPARE(environment.value("CLAUDE_CONFIG_DIR").toString(),
                 Path("config"));
        const QString executable =
            environment.value("CLAUDE_CODE_EXECUTABLE").toString();
        QCOMPARE(executable,
                 Path("data/claude-acp/" + VERSION + "/claude-not-installed"));
        QVERIFY(!QFileInfo::exists(executable));
        QVERIFY(starts.first().value("args").toArray().isEmpty());
        const QJsonObject initialize = AcpRequests("initialize").first();
        QCOMPARE(
            initialize.value("params").toObject(),
            (QJsonObject{
                {"protocolVersion", 1},
                {"clientCapabilities",
                 QJsonObject{
                     {"session", QJsonObject{{"cursors", QJsonObject{}}}}}}}));
    }

    void ACrashedAdapterIsStartedAgain() {
        const QJsonObject crash{{"crash", true}};
        Script(SID1,
               QJsonArray{crash, crash, Play("plain_turn.updates.ndjson")});
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(ItemIds(result.value("items").toArray()), "c0,c1");
        QCOMPARE(Starts().size(), 3);
    }

    void ThreeCrashesInARowFailTheRuntime() {
        Script(SID1, QJsonArray{QJsonObject{{"crash", true}}});
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         const auto runtimes =
                             Backend_.Of("claude.chat.runtime");
                         return !runtimes.isEmpty() &&
                                runtimes.last().value("state").toString() ==
                                    "failed";
                     },
                     TIMEOUT_MS),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(Backend_.Of("claude.chat.runtime")
                     .last()
                     .value("problem")
                     .toString(),
                 "fake adapter crashed");
        QCOMPARE(Starts().size(), 3);
    }

    void AnAdapterThatCannotReadSessionsFailsTheRuntime_data() {
        QTest::addColumn<QString>("control");
        QTest::addColumn<QString>("problem");
        QTest::newRow("exit")
            << QStringLiteral(R"({"mode":"exit","stderr":"cannot start"})")
            << QStringLiteral("cannot start");
        QTest::newRow("unsupported")
            << QStringLiteral(R"({"mode":"unsupported"})")
            << QStringLiteral("Claude ACP adapter 9.9.9 cannot read sessions");
    }
    void AnAdapterThatCannotReadSessionsFailsTheRuntime() {
        QFETCH(QString, control);
        QFETCH(QString, problem);
        WriteFile(Control("initialize.json"), control.toUtf8());
        QVERIFY(StartBackend());
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         const auto runtimes =
                             Backend_.Of("claude.chat.runtime");
                         return !runtimes.isEmpty() &&
                                runtimes.last().value("state").toString() ==
                                    "failed";
                     },
                     TIMEOUT_MS),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(Backend_.Of("claude.chat.runtime")
                     .last()
                     .value("problem")
                     .toString(),
                 problem);
    }

    // While the reading is not ready open answers at once with no items, and
    // the reset comes with the readiness; send does not depend on it.
    void OpenBeforeTheConsent() {
        Backend_.Document = QJsonObject{};
        QVERIFY(StartBackend());
        const QJsonObject result = Backend_.Open().value("result").toObject();
        QCOMPARE(result.value("items").toArray().size(), 0);
        QCOMPARE(result.value("runtime").toObject().value("state").toString(),
                 "consent");
        QVERIFY(!QFileInfo::exists(Control("starts.ndjson")));
        QVERIFY(Backend_
                    .Run("claude.chat.send",
                         QJsonObject{{"session", "s1"}, {"text", "hi"}})
                    .contains("result"));
        Backend_.Event("store.changed",
                       {{"plugin", "claude"},
                        {"document", QJsonObject{{"chatAdapter", "allowed"}}}});
        QVERIFY2(Backend_.WaitFor("claude.chat.s1.reset", 1),
                 qUtf8Printable(Backend_.Describe()));
        QCOMPARE(ItemIds(Backend_.Of("claude.chat.s1.reset")
                             .first()
                             .value("items")
                             .toArray()),
                 "c0,c1");
    }

    // The files of a session (design.md §7, "Файлы сессии"): a session s2 of
    // its own folder, with a transcript that the tests add lines to.
    QString FilesCwd() const { return Path("work/files"); }
    void FilesSession(const QString& id, const QString& sid) {
        Agents({Entry("s1", "working", SID1),
                Entry(id, "working", sid, FilesCwd())});
    }
    // The records first..last of file_tools_real.jsonl, a real session of
    // Claude Code 2.1.346 (see the README there), with its cwd put at ours.
    // 0-1 make out/chart.csv, 2-3 copy to out/shot.png, 8-9 write notes.md.
    QByteArray RealRecords(int first, int last) const {
        QFile file(QStringLiteral(FIXTURES_DIR) +
                   "/claude_acp/file_tools_real.jsonl");
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray text = file.readAll();
        text.replace("/home/user/project", FilesCwd().toUtf8());
        const QList<QByteArray> lines = text.split('\n');
        QByteArray result;
        for (int i = first; i <= last; ++i) {
            result += lines.at(i) + '\n';
        }
        return result;
    }
    // A time after the last record of the fixture: a file written then is
    // not older than any record.
    static QDateTime AfterRecords() {
        return QDateTime::fromString("2026-12-17T07:12:00.000Z",
                                     Qt::ISODateWithMs);
    }
    void WriteFileAt(const QString& path, const QDateTime& mtime) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("x");
        QVERIFY(file.flush());
        QVERIFY(file.setFileTime(mtime, QFileDevice::FileModificationTime));
    }
    void AppendTo(const QString& path, const QByteArray& content) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write(content);
    }
    // The paths of {files: [...]}.
    static QStringList FilePaths(const QJsonObject& payload) {
        QStringList paths;
        for (const QJsonValue file : payload.value("files").toArray()) {
            paths.append(file.toObject().value("path").toString());
        }
        return paths;
    }
    QString Canonical(const QString& path) const {
        return QFileInfo(path).canonicalFilePath();
    }

private slots:
    void FilesOpenListsTheFilesTheSessionNamed() {
        FilesSession("s2", SID2);
        // The CSV, the copy (its source icon.png is not there) and the note.
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()),
                 RealRecords(0, 3) + RealRecords(8, 9));
        WriteFileAt(FilesCwd() + "/out/chart.csv", AfterRecords());
        WriteFileAt(FilesCwd() + "/out/shot.png", AfterRecords());
        WriteFileAt(FilesCwd() + "/notes.md", AfterRecords());
        QVERIFY(StartBackend());
        const QJsonObject result =
            Backend_.Run("claude.files.open", Backend::Session("s2"))
                .value("result")
                .toObject();
        QStringList paths = FilePaths(result);
        paths.sort();
        QStringList expected{Canonical(FilesCwd() + "/out/chart.csv"),
                             Canonical(FilesCwd() + "/out/shot.png"),
                             Canonical(FilesCwd() + "/notes.md")};
        expected.sort();
        QCOMPARE(paths, expected);
        const QJsonObject first = result.value("files").toArray()[0].toObject();
        QCOMPARE(first.value("size").toInt(), 1);
        QVERIFY(first.value("mtime").toDouble() > 0);
        QVERIFY(Backend_.Run("claude.files.open", Backend::Session("nope"))
                    .contains("error"));
        QVERIFY(
            Backend_.Run("claude.files.open", QJsonObject{}).contains("error"));
    }

    void ANewLineAndFileArePublished() {
        FilesSession("s2", SID2);
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()), RealRecords(0, 1));
        WriteFileAt(FilesCwd() + "/out/chart.csv", AfterRecords());
        QVERIFY(StartBackend());
        QCOMPARE(
            FilePaths(Backend_.Run("claude.files.open", Backend::Session("s2"))
                          .value("result")
                          .toObject())
                .size(),
            1);
        WriteFileAt(FilesCwd() + "/notes.md", AfterRecords());
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()), RealRecords(8, 9));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.files.s2.changed").isEmpty(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            FilePaths(Backend_.Of("claude.files.s2.changed").last()).size(), 2,
            TIMEOUT_MS);
    }

    // The listing poll checks the files again: a file that a background job
    // writes later is in the list with no new line.
    void AFileThatComesLaterIsFoundByThePoll() {
        FilesSession("s2", SID2);
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()), RealRecords(8, 9));
        QVERIFY(QDir().mkpath(FilesCwd()));
        QVERIFY(StartBackend());
        QVERIFY(
            FilePaths(Backend_.Run("claude.files.open", Backend::Session("s2"))
                          .value("result")
                          .toObject())
                .isEmpty());
        WriteFileAt(FilesCwd() + "/notes.md", AfterRecords());
        QTRY_COMPARE_WITH_TIMEOUT(
            FilePaths(Backend_.Of("claude.files.s2.changed").value(0)),
            QStringList{Canonical(FilesCwd() + "/notes.md")}, TIMEOUT_MS);
        // And a deleted one drops out.
        QVERIFY(QFile::remove(FilesCwd() + "/notes.md"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Backend_.Of("claude.files.s2.changed").size() >= 2 &&
                FilePaths(Backend_.Of("claude.files.s2.changed").last())
                    .isEmpty(),
            TIMEOUT_MS);
    }

    void ASubagentTranscriptIsRead() {
        FilesSession("s2", SID2);
        const QString transcript = Transcript(Dir_->path(), SID2, FilesCwd());
        AppendTo(transcript, "{}\n");
        WriteFileAt(FilesCwd() + "/notes.md", AfterRecords());
        AppendTo(transcript.chopped(6) + "/subagents/agent-a1.jsonl",
                 RealRecords(8, 9));
        QVERIFY(StartBackend());
        QCOMPARE(
            FilePaths(Backend_.Run("claude.files.open", Backend::Session("s2"))
                          .value("result")
                          .toObject()),
            QStringList{Canonical(FilesCwd() + "/notes.md")});
    }

    // `/clear`: the listing gives the session another transcript, and the
    // list is that of the new one (the old one is still there).
    void AClearedSessionListsTheFilesOfTheNewTranscript() {
        const QString sid3 = "33333333-3333-4333-8333-333333333333";
        FilesSession("s2", SID2);
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()), RealRecords(0, 1));
        WriteFileAt(FilesCwd() + "/out/chart.csv", AfterRecords());
        QVERIFY(StartBackend());
        QCOMPARE(
            FilePaths(Backend_.Run("claude.files.open", Backend::Session("s2"))
                          .value("result")
                          .toObject()),
            QStringList{Canonical(FilesCwd() + "/out/chart.csv")});
        AppendTo(Transcript(Dir_->path(), sid3, FilesCwd()), RealRecords(8, 9));
        WriteFileAt(FilesCwd() + "/notes.md", AfterRecords());
        Agents({Entry("s1", "working", SID1),
                Entry("s2", "working", sid3, FilesCwd())});
        QTRY_COMPARE_WITH_TIMEOUT(
            FilePaths(Backend_.Of("claude.files.s2.changed").value(0)),
            QStringList{Canonical(FilesCwd() + "/notes.md")}, TIMEOUT_MS);
    }

    // A plan in <CLAUDE_CONFIG_DIR>/plans is listed, as a plan, though it is
    // not under the cwd.
    void APlanOfThePlansFolderHasTheKindPlan() {
        FilesSession("s2", SID2);
        const QString plan =
            Path("config/plans/plan-how-to-add-vectorized-cook.md");
        // A captured plan mode session (Claude Code 2.1.346), its paths
        // swapped for those of the test.
        QFile fixture(QStringLiteral(FIXTURES_DIR) +
                      "/claude_acp/plan_mode_real.jsonl");
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        QByteArray records = fixture.readAll();
        records.replace("/home/user/.claude", Path("config").toUtf8());
        records.replace("/home/user/project", FilesCwd().toUtf8());
        AppendTo(Transcript(Dir_->path(), SID2, FilesCwd()), records);
        WriteFile(plan, "# Plan");
        QVERIFY(QDir().mkpath(FilesCwd()));
        QVERIFY(StartBackend());
        const QJsonArray files =
            Backend_.Run("claude.files.open", Backend::Session("s2"))
                .value("result")
                .toObject()
                .value("files")
                .toArray();
        QCOMPARE(files.size(), 1);
        QCOMPARE(files[0].toObject().value("path").toString(), Canonical(plan));
        QCOMPARE(files[0].toObject().value("kind").toString(), "plan");
    }

    // s3 is the barrier: its events come after those of s2 at each check.
    void AClosedSessionPublishesNothing() {
        Agents({Entry("s1", "working", SID1),
                Entry("s2", "working", SID2, FilesCwd()),
                Entry("s3", "working", "33333333-3333-4333-8333-333333333333",
                      FilesCwd())});
        const QString s2 = Transcript(Dir_->path(), SID2, FilesCwd());
        const QString s3 = Transcript(
            Dir_->path(), "33333333-3333-4333-8333-333333333333", FilesCwd());
        AppendTo(s2, "{}\n");
        AppendTo(s3, "{}\n");
        QVERIFY(StartBackend());
        for (const char* id : {"s2", "s3"}) {
            QVERIFY(!Backend_.Run("claude.files.open", Backend::Session(id))
                         .contains("error"));
        }
        QVERIFY(!Backend_.Run("claude.files.close", Backend::Session("s2"))
                     .contains("error"));
        WriteFileAt(FilesCwd() + "/out/chart.csv", AfterRecords());
        AppendTo(s2, RealRecords(0, 1));
        AppendTo(s3, RealRecords(0, 1));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.files.s3.changed").isEmpty(), TIMEOUT_MS);
        QVERIFY(Backend_.Of("claude.files.s2.changed").isEmpty());
    }

    // The read of s2 stands in the open of its transcript, a FIFO with no
    // writer: the backend answers the chats meanwhile.
    void AFilesReadThatStandsDoesNotHoldTheChat() {
        FilesSession("s2", SID2);
        const QString fifo = MakeFifo(SID2);
        QVERIFY(!fifo.isEmpty());
        QVERIFY(StartBackend());
        const qint64 files =
            Backend_.Send("claude.files.open", Backend::Session("s2"));
        QVERIFY(Backend_.Open().contains("result"));
        QVERIFY(!Backend_.Answered(files));
        const int writer = Release(fifo);
        QVERIFY(writer >= 0);
        QVERIFY(Backend_.Await(files).contains("result"));
        // The backend first: a listing with no writer would stand in the open.
        Backend_.Stop();
        ::close(writer);
    }

    // The open and the close both wait behind the standing read: the close
    // counts, so the session is not watched.
    void ACloseBeforeTheAnswerOfItsOpenCounts() {
        Agents({Entry("s2", "working", SID2, FilesCwd()),
                Entry("s3", "working", SID1, FilesCwd()),
                Entry("s4", "working", "44444444-4444-4444-8444-444444444444",
                      FilesCwd())});
        const QString fifo = MakeFifo(SID2);
        QVERIFY(!fifo.isEmpty());
        const QString s3 = Transcript(Dir_->path(), SID1, FilesCwd());
        const QString s4 = Transcript(
            Dir_->path(), "44444444-4444-4444-8444-444444444444", FilesCwd());
        AppendTo(s3, "{}\n");
        AppendTo(s4, "{}\n");
        QVERIFY(StartBackend());
        Backend_.Send("claude.files.open", Backend::Session("s2"));
        const qint64 open =
            Backend_.Send("claude.files.open", Backend::Session("s3"));
        const qint64 close =
            Backend_.Send("claude.files.close", Backend::Session("s3"));
        QVERIFY(Backend_.Await(close).contains("result"));
        QVERIFY(!Backend_.Answered(open));
        const int writer = Release(fifo);
        QVERIFY(writer >= 0);
        QVERIFY(Backend_.Await(open).contains("result"));
        QVERIFY(!Backend_.Run("claude.files.open", Backend::Session("s4"))
                     .contains("error"));
        WriteFileAt(FilesCwd() + "/out/chart.csv", AfterRecords());
        AppendTo(s3, RealRecords(0, 1));
        AppendTo(s4, RealRecords(0, 1));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Backend_.Of("claude.files.s4.changed").isEmpty(), TIMEOUT_MS);
        QVERIFY(Backend_.Of("claude.files.s3.changed").isEmpty());
        // The backend first: a listing with no writer would stand in the open.
        Backend_.Stop();
        ::close(writer);
    }

    void TheBackendEndsWellWithAFilesReadGoing() {
        FilesSession("s2", SID2);
        const QString fifo = MakeFifo(SID2);
        QVERIFY(!fifo.isEmpty());
        QVERIFY(StartBackend());
        Backend_.Send("claude.files.open", Backend::Session("s2"));
        QVERIFY(Backend_.Open().contains("result"));
        Backend_.CloseInput();
        // The writer lets the read go on; the backend that has ended before
        // it got to the FIFO needs none.
        int writer = -1;
        QVERIFY(QTest::qWaitFor(
            [&] {
                writer = ::open(QFile::encodeName(fifo).constData(),
                                O_WRONLY | O_NONBLOCK);
                return writer >= 0 || Backend_.Ended();
            },
            TIMEOUT_MS));
        QVERIFY(Backend_.EndedWell());
        if (writer >= 0) {
            ::close(writer);
        }
    }

    void AReopenedFilesPanelReadsOnlyWhatWasAdded_data() {
        QTest::addColumn<QStringList>("flags");
        QTest::addColumn<int>("files");
        QTest::newRow("kept") << QStringList{} << 3;
        // Nothing is kept: the read from the start sees the new record only.
        QTest::newRow("not kept") << QStringList{"--max-warm-chats", "0"} << 1;
    }
    // What was read before the close is spoiled in place: a panel that read it
    // again would not list its files.
    void AReopenedFilesPanelReadsOnlyWhatWasAdded() {
        QFETCH(QStringList, flags);
        QFETCH(int, files);
        FilesSession("s2", SID2);
        const QString transcript = Transcript(Dir_->path(), SID2, FilesCwd());
        AppendTo(transcript, RealRecords(0, 3));
        for (const char* name :
             {"/out/chart.csv", "/out/shot.png", "/notes.md"}) {
            WriteFileAt(FilesCwd() + name, AfterRecords());
        }
        QVERIFY(StartBackend(flags));
        const auto open = [this] {
            return FilePaths(
                Backend_.Run("claude.files.open", Backend::Session("s2"))
                    .value("result")
                    .toObject());
        };
        QCOMPARE(open().size(), 2);
        QVERIFY(Backend_.Run("claude.files.close", Backend::Session("s2"))
                    .contains("result"));
        QFile file(transcript);
        QVERIFY(file.open(QIODevice::ReadWrite));
        const qint64 size = file.size();
        file.write(QByteArray(size - 1, ' ') + '\n');
        file.write(RealRecords(8, 9));
        file.close();
        QCOMPARE(open().size(), files);
    }

private:
    // The transcript of s2 as a FIFO; empty when it was not made.
    QString MakeFifo(const QString& sid) const {
        const QString path = Transcript(Dir_->path(), sid, FilesCwd());
        return QDir().mkpath(QFileInfo(path).absolutePath()) &&
                       ::mkfifo(QFile::encodeName(path).constData(), 0600) == 0
                   ? path
                   : QString();
    }
    // Waits for the reader of the FIFO to stand in its open and lets it go;
    // the writer's end, to be closed by the caller, or -1.
    static int Release(const QString& fifo) {
        int writer = -1;
        (void)QTest::qWaitFor(
            [&] {
                writer = ::open(QFile::encodeName(fifo).constData(),
                                O_WRONLY | O_NONBLOCK);
                return writer >= 0;
            },
            TIMEOUT_MS);
        return writer;
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    Backend Backend_;
};

QTEST_MAIN(ClaudeChatReaderTest)
#include "claude_chat_reader_test.moc"
