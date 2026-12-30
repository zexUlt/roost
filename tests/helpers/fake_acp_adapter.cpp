// A stand-in for claude-agent-acp (design.md §7, "Chat Claude"): ACP v1 over
// stdio, one JSON message per line. It answers `initialize` and plays
// `_session/read` from the streams in tests/fixtures/claude_acp/, steered by
// files in <CLAUDE_CONFIG_DIR>/fake-acp/ that the test writes:
//
//   initialize.json  {mode: "ok" (default) | "hang" | "exit" | "unsupported",
//                     stderr?}           what `initialize` does; "exit" prints
//                                        `stderr` and exits with 3
//   <sessionId>.json {steps: [step...]}  the n-th read of the session (over
//                                        all runs of the adapter) does
//                                        steps[min(n, last)]:
//       {file, group?}   the updates of group `group` (0) of that file of the
//                        fixtures, with the session id replaced, then the
//                        response with a cursor `cursor-<n>`
//       {empty: true}    the response `{}`: no cursor
//       {error: {code, message, data?}}
//       {invalidCursor: true}  invalid_cursor if the read goes by a cursor
//       {hang: true}     no answer, ever
//       {crash: true}    prints a line to stderr and exits with 3
//       {giant: true}    a line of 16 MiB and one byte, no end of line
//       {delayMs: n}     (any step) waits n ms before it acts
//       {gate: name}     (any step) waits until the file `name` is in this
//                        directory; a gate the test opens, not a time
//
// The service session of the limits (design.md §7), steered by quota.json:
//   {newSession: "error"?,      `session/new` answers an error, else a session
//                               `quota-session-<n>` (the n-th, over all runs)
//    hangNew: true?,            `session/new` is never answered
//    commands: [command...]?,   the `availableCommands` of the `session/update`
//                               that follows the answer to `session/new`
//                               (AvailableCommand of ACP: {name, description,
//                               input: {hint}|null}); absent: a list of the
//                               shapes claude-agent-acp 0.117.1 gives, with an
//                               MCP prompt in it; `noCommands: true`: no update
//    mode: "unsupported"|"exit"?, what `initialize` does, as in initialize.json
//    modes: [mode...]?,         the same for the n-th start (over all runs):
//                               modes[min(n, last)]; `mode` is the default
//    stderr: line?,             the second adapter writes it at `initialize`
//    stderrLines: n?,           and n distinct lines `distinct line <i>`, the
//                               same n again after them
//    stderrLong: n?,            and n bytes in blocks of 4096, each `block <i>
//    `
//                               and `x`, with no newline, then `long-end`
//    stderrSplit: text?,        and the line `<text>-end` in two writes, `text`
//                               first, with a pause between
//    noCapability: true?,       `initialize` has no `agentCapabilities.quota`
//    steps: [step...]}          the n-th `quota/status` (over all runs) does
//                               steps[min(n, last)]:
//       {pools: [...]}   the answer `{pools}`; with `push: {pools}` it sends
//                        `quota/status_update` right after the answer
//       {empty: true}    `{pools: []}`
//       {error: {code, message}}
//       {hang: true}     no answer, ever
//       {waitForNext: true}  (any step) answers only when the next request of
//                        the client has come (it timed out and went on)
// `session/close` is answered with `{}`.
//
// It writes starts.ndjson ({pid, env, args} per start) and requests.ndjson
// (each request, as it came) into the same directory.
//
// A start whose CLAUDE_CODE_EXECUTABLE is set and no `claude-not-installed` is
// the second adapter, the one of the limits: it writes quota-starts.ndjson and
// quota-requests.ndjson instead (and quota-status-times.ndjson: {at} in ms of
// each `quota/status`), and `initialize.json` does not steer it, quota.json
// does.

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QThread>

#include <poll.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {

const QString FIXTURE_SESSION =
    QStringLiteral("00000000-0000-4000-8000-000000000001");

// The third adapter, the one of the subagents: its config directory is of the
// backend and has no controls, those of the test are beside its HOME.
bool IsSubagentInstance() {
    return !QFile::exists(qEnvironmentVariable("CLAUDE_CONFIG_DIR") +
                          QStringLiteral("/fake-acp"));
}

QString ControlDirectory() {
    return (IsSubagentInstance()
                ? qEnvironmentVariable("HOME") + QStringLiteral("/../config")
                : qEnvironmentVariable("CLAUDE_CONFIG_DIR")) +
           QStringLiteral("/fake-acp");
}

QJsonObject ReadJson(const QString& name) {
    QFile file(ControlDirectory() + u'/' + name);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool IsQuotaInstance() {
    const QString executable = qEnvironmentVariable("CLAUDE_CODE_EXECUTABLE");
    return !executable.isEmpty() &&
           !executable.endsWith(QStringLiteral("claude-not-installed"));
}

void Append(const QString& name, const QByteArray& line) {
    QFile file(ControlDirectory() + u'/' +
               (IsQuotaInstance() ? QStringLiteral("quota-") : QString()) +
               name);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        file.write(line + '\n');
    }
}

void Out(const QByteArray& line) {
    std::fwrite(line.constData(), 1, static_cast<std::size_t>(line.size()),
                stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void Reply(const QJsonValue& id, const QJsonObject& body) {
    QJsonObject message{{"jsonrpc", "2.0"}, {"id", id}};
    for (auto it = body.begin(); it != body.end(); ++it) {
        message.insert(it.key(), it.value());
    }
    Out(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

[[noreturn]] void Die(const QString& message) {
    std::fprintf(stderr, "%s\n", qUtf8Printable(message));
    std::fflush(stderr);
    std::_Exit(3);
}

[[noreturn]] void Hang() {
    for (;;) {
        QThread::sleep(1);
    }
}

// The lines of the n-th group of a stream: each group ends with a response.
QList<QByteArray> Group(const QString& file, int group) {
    QFile stream(file.startsWith(u'/')
                     ? file
                     : QStringLiteral(FIXTURES_DIR "/claude_acp/") + file);
    QList<QByteArray> lines;
    if (!stream.open(QIODevice::ReadOnly)) {
        return lines;
    }
    int current = 0;
    for (const QByteArray& line : stream.readAll().split('\n')) {
        if (line.isEmpty()) {
            continue;
        }
        const QJsonObject message = QJsonDocument::fromJson(line).object();
        const bool response =
            !message.contains("method") && message.contains("id");
        if (current == group && !response) {
            lines.append(line);
        }
        if (response && ++current > group) {
            break;
        }
    }
    return lines;
}

void Initialize(const QJsonValue& id) {
    const QJsonObject control =
        ReadJson(IsQuotaInstance() ? "quota.json" : "initialize.json");
    QString mode = control.value("mode").toString("ok");
    const QJsonArray modes = control.value("modes").toArray();
    // The starts before this one wrote a line each.
    const QString counted = ControlDirectory() +
                            (IsQuotaInstance() ? "/quota-" : "/") +
                            "initialize.ndjson";
    qsizetype start = 0;
    if (QFile seen(counted); seen.open(QIODevice::ReadOnly)) {
        start = seen.readAll().count('\n');
    }
    if (!modes.isEmpty()) {
        mode =
            modes.at(std::min<qsizetype>(start, modes.size() - 1)).toString();
    }
    // Tells a test which mode this start read: starts.ndjson comes before it.
    Append("initialize.ndjson", QJsonDocument(QJsonObject{{"mode", mode}})
                                    .toJson(QJsonDocument::Compact));
    if (mode == "hang") {
        Hang();
    }
    if (mode == "exit") {
        Die(control.value("stderr").toString("exited"));
    }
    if (mode == "unsupported") {
        Reply(id, {{"result", QJsonObject{{"protocolVersion", 1}}}});
        return;
    }
    const QString stderrLine =
        ReadJson("quota.json").value("stderr").toString();
    if (IsQuotaInstance() && !stderrLine.isEmpty()) {
        std::fprintf(stderr, "%s\n", qUtf8Printable(stderrLine));
        std::fflush(stderr);
    }
    const int distinct = ReadJson("quota.json").value("stderrLines").toInt();
    if (IsQuotaInstance() && distinct > 0) {
        for (int round = 0; round < 2; ++round) {
            for (int i = 0; i < distinct; ++i) {
                std::fprintf(stderr, "distinct line %d\n", i);
            }
        }
        std::fflush(stderr);
    }
    const int longBytes = ReadJson("quota.json").value("stderrLong").toInt();
    if (IsQuotaInstance() && longBytes > 0) {
        constexpr int blockSize = 4096;
        for (int i = 0; i * blockSize < longBytes; ++i) {
            const QByteArray head = "block " + QByteArray::number(i) + " ";
            const QByteArray block =
                head +
                QByteArray(blockSize - static_cast<int>(head.size()), 'x');
            std::fwrite(block.constData(), 1,
                        static_cast<std::size_t>(block.size()), stderr);
        }
        std::fprintf(stderr, "\nlong-end\n");
        std::fflush(stderr);
    }
    const QString split =
        ReadJson("quota.json").value("stderrSplit").toString();
    if (IsQuotaInstance() && !split.isEmpty()) {
        std::fprintf(stderr, "%s", qUtf8Printable(split));
        std::fflush(stderr);
        // The reader of the pipe gets the first half and goes on to wait.
        QThread::msleep(300);
        std::fprintf(stderr, "-end\n");
        std::fflush(stderr);
    }
    const bool capable = !ReadJson("quota.json").value("noCapability").toBool();
    Reply(
        id,
        {{"result",
          QJsonObject{
              {"protocolVersion", 1},
              {"agentCapabilities",
               capable ? QJsonObject{{"quota", QJsonObject{}}} : QJsonObject{}},
              {"_meta", QJsonObject{{"sessionRead",
                                     QJsonObject{{"supported", true}}}}}}}});
}

void ReadSession(const QJsonValue& id, const QJsonObject& params) {
    const QString session = params.value("sessionId").toString();
    if (IsSubagentInstance()) {
        // As claude-agent-acp 0.117.1 does (a probe): no file is -32002, and a
        // transcript of `isSidechain` records gives the result `{}`.
        QFile transcript(qEnvironmentVariable("CLAUDE_CONFIG_DIR") +
                         QStringLiteral("/projects/subagents/") + session +
                         QStringLiteral(".jsonl"));
        if (!transcript.open(QIODevice::ReadOnly)) {
            Reply(id,
                  {{"error", QJsonObject{{"code", -32002},
                                         {"message", "Resource not found"}}}});
            return;
        }
        if (transcript.readAll().contains("\"isSidechain\":true")) {
            Reply(id, {{"result", QJsonObject{}}});
            return;
        }
    }
    // The count of the reads survives a restart of the adapter.
    const QString counterName = session + QStringLiteral(".count");
    int n = 0;
    {
        QFile counter(ControlDirectory() + u'/' + counterName);
        if (counter.open(QIODevice::ReadOnly)) {
            n = counter.readAll().trimmed().toInt();
        }
    }
    {
        QFile counter(ControlDirectory() + u'/' + counterName);
        if (counter.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            counter.write(QByteArray::number(n + 1));
        }
    }
    const QJsonArray steps =
        ReadJson(session + QStringLiteral(".json")).value("steps").toArray();
    if (steps.isEmpty()) {
        Reply(id, {{"error", QJsonObject{{"code", -32002},
                                         {"message", "Resource not found"}}}});
        return;
    }
    const QJsonObject step = steps.at(qMin(n, steps.size() - 1)).toObject();
    if (step.contains("delayMs")) {
        QThread::msleep(
            static_cast<unsigned long>(step.value("delayMs").toInt()));
    }
    if (step.contains("gate")) {
        const QString gate =
            ControlDirectory() + u'/' + step.value("gate").toString();
        while (!QFile::exists(gate)) {
            QThread::msleep(10);
        }
    }
    if (step.value("hang").toBool()) {
        Hang();
    }
    if (step.value("crash").toBool()) {
        Die("fake adapter crashed");
    }
    if (step.value("giant").toBool()) {
        const QByteArray pad(16 * 1024 * 1024 + 1, 'x');
        std::fwrite(pad.constData(), 1, static_cast<std::size_t>(pad.size()),
                    stdout);
        std::fflush(stdout);
        Hang();
    }
    const bool byCursor =
        params.value("replayFrom").toObject().value("type").toString() ==
        QStringLiteral("cursor");
    if (step.value("invalidCursor").toBool() && byCursor) {
        Reply(id, {{"error",
                    QJsonObject{
                        {"code", -32602},
                        {"message", "Invalid cursor"},
                        {"data", QJsonObject{{"reason", "invalid_cursor"}}}}}});
        return;
    }
    if (step.contains("error")) {
        Reply(id, {{"error", step.value("error")}});
        return;
    }
    if (step.value("empty").toBool()) {
        Reply(id, {{"result", QJsonObject{}}});
        return;
    }
    for (QByteArray line :
         Group(step.value("file").toString(), step.value("group").toInt())) {
        line.replace(FIXTURE_SESSION.toUtf8(), session.toUtf8());
        Out(line);
    }
    Reply(id, {{"result", QJsonObject{{"cursorId",
                                       QStringLiteral("cursor-%1").arg(n)}}}});
}

// The start and the end of a read, with the time, for the tests of the pause.
void Read(const QJsonValue& id, const QJsonObject& params) {
    const auto mark = [](const char* what) {
        Append("times.ndjson",
               QJsonDocument(
                   QJsonObject{{"event", what},
                               {"ms", QDateTime::currentMSecsSinceEpoch()}})
                   .toJson(QJsonDocument::Compact));
    };
    mark("start");
    ReadSession(id, params);
    mark("end");
}

// The n-th call of `name` (over all runs), from 0.
int Count(const QString& name) {
    int n = 0;
    {
        QFile counter(ControlDirectory() + u'/' + name);
        if (counter.open(QIODevice::ReadOnly)) {
            n = counter.readAll().trimmed().toInt();
        }
    }
    QFile counter(ControlDirectory() + u'/' + name);
    if (counter.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        counter.write(QByteArray::number(n + 1));
    }
    return n;
}

// Until the client has written the next line (or closed the pipe).
void WaitForNextRequest() {
    pollfd input{STDIN_FILENO, POLLIN, 0};
    while (::poll(&input, 1, 10) == 0) {
    }
}

void NewSession(const QJsonValue& id) {
    const int n = Count(QStringLiteral("quota-new.count"));
    if (ReadJson("quota.json").value("hangNew").toBool()) {
        return;
    }
    if (ReadJson("quota.json").value("newSession").toString() == "error") {
        Reply(id, {{"error", QJsonObject{{"code", -32603},
                                         {"message", "cannot start claude"}}}});
        return;
    }
    const QString session = QStringLiteral("quota-session-%1").arg(n);
    Reply(id, {{"result", QJsonObject{{"sessionId", session}}}});
    const QJsonObject control = ReadJson("quota.json");
    if (control.value("noCommands").toBool()) {
        return;
    }
    // The shapes of the update of claude-agent-acp 0.117.1
    // (src/slash-commands.ts, getAvailableSlashCommands): a command with an
    // argument hint has `input: {hint}`, one without it `input: null`; an MCP
    // prompt is `mcp:<server>:<prompt>`; `/mcp` is the adapter's own.
    const QJsonArray commands =
        control.contains("commands")
            ? control.value("commands").toArray()
            : QJsonArray{
                  QJsonObject{
                      {"name", "compact"},
                      {"description",
                       "Clear conversation history but "
                       "keep a summary in context"},
                      {"input", QJsonObject{{"hint", "<instructions>"}}}},
                  QJsonObject{{"name", "context"},
                              {"description", "Show current context usage"},
                              {"input", QJsonValue::Null}},
                  QJsonObject{{"name", "mcp:srv:prompt"},
                              {"description", "A prompt of an MCP server"},
                              {"input", QJsonValue::Null}},
                  QJsonObject{{"name", "mcp"},
                              {"description", "Manage MCP servers"},
                              {"input", QJsonValue::Null}}};
    Out(QJsonDocument(
            QJsonObject{
                {"jsonrpc", "2.0"},
                {"method", "session/update"},
                {"params",
                 QJsonObject{{"sessionId", session},
                             {"update",
                              QJsonObject{{"sessionUpdate",
                                           "available_commands_update"},
                                          {"availableCommands", commands}}}}}})
            .toJson(QJsonDocument::Compact));
}

void QuotaStatus(const QJsonValue& id) {
    int n = 0;
    {
        QFile counter(ControlDirectory() + QStringLiteral("/quota.count"));
        if (counter.open(QIODevice::ReadOnly)) {
            n = counter.readAll().trimmed().toInt();
        }
    }
    {
        QFile counter(ControlDirectory() + QStringLiteral("/quota.count"));
        if (counter.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            counter.write(QByteArray::number(n + 1));
        }
    }
    Append(
        "status-times.ndjson",
        QJsonDocument(QJsonObject{{"at", QDateTime::currentMSecsSinceEpoch()}})
            .toJson(QJsonDocument::Compact));
    const QJsonArray steps = ReadJson("quota.json").value("steps").toArray();
    const QJsonObject step =
        steps.isEmpty() ? QJsonObject{{"empty", true}}
                        : steps.at(qMin(n, steps.size() - 1)).toObject();
    if (step.value("waitForNext").toBool()) {
        WaitForNextRequest();
    }
    if (step.value("hang").toBool()) {
        Hang();
    }
    if (step.contains("error")) {
        Reply(id, {{"error", step.value("error")}});
        return;
    }
    Reply(id, {{"result",
                QJsonObject{{"pools", step.value("empty").toBool()
                                          ? QJsonArray{}
                                          : step.value("pools").toArray()}}}});
    if (step.contains("push")) {
        Out(QJsonDocument(
                QJsonObject{{"jsonrpc", "2.0"},
                            {"method", "quota/status_update"},
                            {"params", step.value("push").toObject()}})
                .toJson(QJsonDocument::Compact));
    }
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QDir().mkpath(ControlDirectory());
    QJsonObject environment;
    const QProcessEnvironment current =
        QProcessEnvironment::systemEnvironment();
    for (const QString& key : current.keys()) {
        environment.insert(key, current.value(key));
    }
    QJsonArray args;
    for (int i = 1; i < argc; ++i) {
        args.append(QString::fromLocal8Bit(argv[i]));
    }
    Append("starts.ndjson",
           QJsonDocument(QJsonObject{{"pid", static_cast<qint64>(::getpid())},
                                     {"env", environment},
                                     {"args", args}})
               .toJson(QJsonDocument::Compact));

    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) {
        return 2;
    }
    while (true) {
        const QByteArray line = input.readLine();
        if (line.isEmpty()) {
            if (input.atEnd()) {
                return 0;
            }
            continue;
        }
        Append("requests.ndjson", line.trimmed());
        const QJsonObject message = QJsonDocument::fromJson(line).object();
        const QString method = message.value("method").toString();
        if (method == "initialize") {
            Initialize(message.value("id"));
        } else if (method == "_session/read") {
            Read(message.value("id"), message.value("params").toObject());
        } else if (method == "session/new") {
            NewSession(message.value("id"));
        } else if (method == "quota/status") {
            QuotaStatus(message.value("id"));
        } else if (method == "session/close") {
            Reply(message.value("id"), {{"result", QJsonObject{}}});
        } else if (message.contains("id") && !message.contains("method")) {
            // The answer of the client to a request of ours: none is made.
        } else if (message.contains("id")) {
            Reply(message.value("id"),
                  {{"error", QJsonObject{{"code", -32601},
                                         {"message", "Method not found"}}}});
        }
    }
}
