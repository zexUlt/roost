// A plugin backend for tests: speaks JSON-RPC over stdio one line at a time
// and misbehaves on request. It answers commands.run {command, args}:
//   fixture.echo     the args, null if there are none
//   fixture.pid      its process id
//   fixture.cwd      its working directory
//   fixture.fds      the pipes and sockets it has open besides stdio
//   fixture.stderr   writes the args, a string, to its stderr, answers null
//   fixture.stderrRaw    writes the args, a string, to its stderr as it is
//                    (no newline added) in one write, answers null
//   fixture.stderrLines  args {line, count}: writes `line` and a newline
//                    `count` times, in one write, answers null
//   fixture.stderrBig    args {prefix, bytes}: writes prefix, `bytes` of 'x'
//                    and a newline in one go, answers null
//   fixture.stderrExit   writes the args as stderrRaw does and exits with code
//                    3 without answering
//   fixture.stderrAtClose  answers null, and writes the args as stderrRaw does
//                    when its stdin closes, on the way out
//   fixture.crash    exits with code 3 without answering
//   fixture.garbage  prints a line that is not JSON
//   fixture.stray    answers a request id nobody sent
//   fixture.flood    prints more than a line may hold, without a newline
//   fixture.split    sends the answer in two writes 50 ms apart, after a
//                    notification
//   fixture.ask      sends roostd a request and returns its answer
//   fixture.askAndCrash  sends roostd a request with id "ask" and exits with
//                    code 3 without waiting for the answer
//   fixture.hang     never answers
//   fixture.badError answers with an error that is not an object
//   fixture.empty    answers with neither a result nor an error
//   fixture.stall    never reads its stdin again and never answers, until it is
//                    killed
//   fixture.lastWord answers only when its stdin closes, on the way out
//   fixture.notify   sends each message of the args as it is, then answers
//   fixture.received answers the messages roostd sent that are no command: the
//                    answers to what fixture.notify sent and the notifications
//                    (bus.event), in order, since this process started
//   <agent>.newSession  adds {agent, args} as a line to newSession.runs in the
//                    working directory, answers a session {id, agent, title}
//   fixchat.chat.<verb>, fixchat2.chat.<verb>, claude.chat.<verb>  the chat
//                    commands of an agent `fixchat`, `fixchat2` or `claude`
//                    (07-agent-adapters.md, "Chat"): adds {verb, args} as a
//                    line to chat.calls in the working directory and answers
//                    what chat.json says, read anew for each request:
//                    {"<verb>": {"result": ...} | {"error": {...}}}; for
//                    `history` the key "history:<before>" comes first. A verb
//                    that chat.json lacks answers null. The events of the chat
//                    are published by fixture.notify (bus.publish); an answer
//                    with "publish": {name, payload} publishes that event
//                    first, as the real backend does (the event, then the
//                    answer, on one pipe).
//   fixchat.files.<verb>  the same for the files of a session, with files.calls
//                    and files.json.
// Each agent request is recorded as a line {method, agent} in agent.calls in
// the working directory, before it is answered.
// An agent method such as agent.listSessions {agent, ...} is answered as
// agent.json in the working directory says, read anew for each request:
//   {"<method>": {"<agent>": {"result": ...} | {"error": {...}} | "crash" |
//                            "hang"}}
// An answer under "<agent>/<session>" comes first for a request with a
// session. A "result" or an "error" may come with "delayMs": N, and then it is
// sent after N milliseconds, the backend answering nothing else meanwhile; or
// with "holdUntilFile": path, and then it is sent once that file exists (at
// most 30 s), likewise.
// With --crash-on-start it exits with code 3 at once. It exits with code 0 when
// its stdin closes, or after --linger-ms N more milliseconds.

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

namespace {

void Write(const QByteArray& bytes) {
    std::cout.write(bytes.constData(), bytes.size());
    std::cout.flush();
}

// The bytes to stderr, whole: a short write goes on.
void WriteStderr(const QByteArray& bytes) {
    qsizetype written = 0;
    while (written < bytes.size()) {
        const ssize_t n = ::write(STDERR_FILENO, bytes.constData() + written,
                                  static_cast<size_t>(bytes.size() - written));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return;
        }
        written += n;
    }
}

// What fixture.stderrAtClose writes on the way out.
QByteArray& StderrAtClose() {
    static QByteArray bytes;
    return bytes;
}

void Send(const QJsonObject& message) {
    Write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void Answer(const QJsonValue& id, const QJsonValue& result) {
    Send({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
}

void Fail(const QJsonValue& id, int code, const QString& message) {
    Send({{"jsonrpc", "2.0"},
          {"id", id},
          {"error", QJsonObject{{"code", code}, {"message", message}}}});
}

// The next line of stdin, without its newline; false at the end of input. Read
// in blocks: std::getline takes seconds over a line of 16 MiB.
bool ReadLine(QByteArray& line) {
    static QByteArray buffer;
    static bool ended = false;
    qsizetype scanned = 0;
    for (;;) {
        const qsizetype end = buffer.indexOf('\n', scanned);
        if (end >= 0) {
            line = buffer.first(end);
            buffer.remove(0, end + 1);
            return true;
        }
        scanned = buffer.size();
        char block[1 << 16];
        const ssize_t count =
            ended ? 0 : ::read(STDIN_FILENO, block, sizeof block);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            ended = true;
            line = std::exchange(buffer, QByteArray());
            return !line.isEmpty();
        }
        buffer.append(block, count);
    }
}

QJsonObject ReadMessage() {
    QByteArray line;
    while (ReadLine(line)) {
        const QJsonDocument document = QJsonDocument::fromJson(line);
        if (document.isObject()) {
            return document.object();
        }
    }
    return {};
}

// What roostd sent that is no request of its own: answers and notifications.
QJsonArray& Received() {
    static QJsonArray received;
    return received;
}

void Delay(const QJsonObject& answer);

// fixchat.chat.<verb>: recorded in chat.calls, answered from chat.json (after
// its "delayMs" or "holdUntilFile", as for any answer).
void AnswerChat(const QJsonValue& id, const QString& verb,
                const QJsonValue& args, const QString& stem = "chat") {
    QFile calls(stem + ".calls");
    // Unbuffered: the line is one write(2). The file exists before it, so a
    // reader may still see it empty.
    if (calls.open(QIODevice::WriteOnly | QIODevice::Append |
                   QIODevice::Unbuffered)) {
        calls.write(QJsonDocument(QJsonObject{{"verb", verb}, {"args", args}})
                        .toJson(QJsonDocument::Compact) +
                    '\n');
        // Closed (flushed) before the answer: a test reads the lines as soon
        // as it has the answer.
        calls.close();
    }
    QFile file(stem + ".json");
    const QJsonObject answers =
        file.open(QIODevice::ReadOnly)
            ? QJsonDocument::fromJson(file.readAll()).object()
            : QJsonObject{};
    const QString specific =
        verb + u':' + QString::number(args.toObject().value("before").toInt());
    const QJsonObject answer =
        answers
            .value(verb == "history" && answers.contains(specific) ? specific
                                                                   : verb)
            .toObject();
    Delay(answer);
    if (answer.contains("publish")) {
        Send({{"jsonrpc", "2.0"},
              {"method", "bus.publish"},
              {"params", answer.value("publish")}});
    }
    if (answer.contains("error")) {
        Send(
            {{"jsonrpc", "2.0"}, {"id", id}, {"error", answer.value("error")}});
    } else {
        Answer(id, answer.contains("result") ? answer.value("result")
                                             : QJsonValue());
    }
}

void Run(const QJsonValue& id, const QString& command, const QJsonValue& args,
         QJsonValue& lastWord) {
    if (command.startsWith("fixchat.chat.") ||
        command.startsWith("fixchat2.chat.") ||
        command.startsWith("claude.chat.")) {
        AnswerChat(id, command.sliced(command.indexOf(".chat.") + 6), args);
    } else if (command.startsWith("fixchat.files.")) {
        AnswerChat(id, command.sliced(command.indexOf(".files.") + 7), args,
                   "files");
    } else if (command == "fixture.echo") {
        // Absent args come back as null: a result cannot be absent.
        Answer(id, args.isUndefined() ? QJsonValue() : args);
    } else if (command == "fixture.pid") {
        Answer(id, static_cast<qint64>(getpid()));
    } else if (command == "fixture.cwd") {
        Answer(id, QDir::currentPath());
    } else if (command == "fixture.fds") {
        QJsonArray open;
        for (int fd = 3; fd < 1024; ++fd) {
            struct stat status{};
            if (::fstat(fd, &status) == 0 &&
                (S_ISFIFO(status.st_mode) || S_ISSOCK(status.st_mode))) {
                open.append(fd);
            }
        }
        Answer(id, open);
    } else if (command == "fixture.stderr") {
        std::cerr << args.toString().toStdString() << std::endl;
        Answer(id, QJsonValue());
    } else if (command == "fixture.stderrRaw") {
        WriteStderr(args.toString().toUtf8());
        Answer(id, QJsonValue());
    } else if (command == "fixture.stderrLines") {
        const QByteArray line =
            args.toObject().value("line").toString().toUtf8();
        QByteArray all;
        for (qint64 i = 0; i < args.toObject().value("count").toInteger();
             ++i) {
            all += line + '\n';
        }
        WriteStderr(all);
        Answer(id, QJsonValue());
    } else if (command == "fixture.stderrBig") {
        QByteArray all = args.toObject().value("prefix").toString().toUtf8();
        all += QByteArray(args.toObject().value("bytes").toInt(), 'x');
        all += '\n';
        WriteStderr(all);
        Answer(id, QJsonValue());
    } else if (command == "fixture.stderrExit") {
        WriteStderr(args.toString().toUtf8());
        std::_Exit(3);
    } else if (command == "fixture.stderrAtClose") {
        StderrAtClose() = args.toString().toUtf8();
        Answer(id, QJsonValue());
    } else if (command == "fixture.crash") {
        std::_Exit(3);
    } else if (command == "fixture.garbage") {
        Write("this is not JSON\n");
    } else if (command == "fixture.stray") {
        Answer(id.toInteger() + 1000, true);
    } else if (command == "fixture.flood") {
        const QByteArray chunk(1024 * 1024, 'x');
        for (int i = 0; i < 17; ++i) {
            Write(chunk);
        }
    } else if (command == "fixture.split") {
        Send({{"jsonrpc", "2.0"}, {"method", "fixture.progress"}});
        const QByteArray line = QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                                          {"id", id},
                                                          {"result", "split"}})
                                    .toJson(QJsonDocument::Compact) +
                                '\n';
        Write(line.first(line.size() / 2));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Write(line.sliced(line.size() / 2));
    } else if (command == "fixture.ask") {
        Send(
            {{"jsonrpc", "2.0"}, {"id", "ask"}, {"method", "roostd.anything"}});
        const QJsonObject reply = ReadMessage();
        Answer(id, reply);
    } else if (command == "fixture.askAndCrash") {
        Send(
            {{"jsonrpc", "2.0"}, {"id", "ask"}, {"method", "roostd.anything"}});
        std::_Exit(3);
    } else if (command == "fixture.hang") {
        // No answer.
    } else if (command == "fixture.stall") {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::hours(1));
        }
    } else if (command == "fixture.badError") {
        Send({{"jsonrpc", "2.0"}, {"id", id}, {"error", "boom"}});
    } else if (command == "fixture.empty") {
        Send({{"jsonrpc", "2.0"}, {"id", id}});
    } else if (command == "fixture.lastWord") {
        lastWord = id;
    } else if (command == "fixture.notify") {
        for (const QJsonValue& message : args.toArray()) {
            Send(message.toObject());
        }
        Answer(id, true);
    } else if (command == "fixture.received") {
        Answer(id, Received());
    } else if (command.endsWith(".newSession")) {
        // One line in newSession.runs for each start, so that a test counts
        // them; the session is not listed afterwards.
        const QString agent = command.chopped(QString(".newSession").size());
        QFile runs("newSession.runs");
        if (runs.open(QIODevice::WriteOnly | QIODevice::Append)) {
            runs.write(
                QJsonDocument(QJsonObject{{"agent", agent}, {"args", args}})
                    .toJson(QJsonDocument::Compact) +
                '\n');
            // Closed (flushed) before the answer: a test counts the lines as
            // soon as it has the answer.
            runs.close();
        }
        Answer(id, QJsonObject{{"id", agent + "-started"},
                               {"agent", agent},
                               {"title", "Started by " + agent}});
    } else {
        Fail(id, -32602, QString("unknown command %1").arg(command));
    }
}

void Delay(const QJsonObject& answer) {
    std::this_thread::sleep_for(
        std::chrono::milliseconds(answer.value("delayMs").toInt()));
    const QString gate = answer.value("holdUntilFile").toString();
    if (gate.isEmpty()) {
        return;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!QFile::exists(gate) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void AnswerAgent(const QJsonValue& id, const QString& method,
                 const QJsonObject& params) {
    // One line per request, closed (flushed) before the answer: a test counts
    // the requests the backend has taken.
    QFile calls("agent.calls");
    // Unbuffered: the line is one write(2). The file exists before it, so a
    // reader may still see it empty.
    if (calls.open(QIODevice::WriteOnly | QIODevice::Append |
                   QIODevice::Unbuffered)) {
        calls.write(QJsonDocument(QJsonObject{{"method", method},
                                              {"agent", params.value("agent")}})
                        .toJson(QJsonDocument::Compact) +
                    '\n');
        calls.close();
    }
    QFile file("agent.json");
    const QJsonObject answers =
        file.open(QIODevice::ReadOnly)
            ? QJsonDocument::fromJson(file.readAll()).object()
            : QJsonObject{};
    const QJsonObject forMethod = answers.value(method).toObject();
    const QString agent = params.value("agent").toString();
    const QString session = agent + u'/' + params.value("session").toString();
    const QJsonValue answer = forMethod.contains(session)
                                  ? forMethod.value(session)
                                  : forMethod.value(agent);
    if (answer == QJsonValue("crash")) {
        std::_Exit(3);
    } else if (answer == QJsonValue("hang")) {
        // No answer.
    } else if (answer.toObject().contains("error")) {
        Delay(answer.toObject());
        Send({{"jsonrpc", "2.0"},
              {"id", id},
              {"error", answer.toObject().value("error")}});
    } else if (answer.toObject().contains("result")) {
        Delay(answer.toObject());
        Answer(id, answer.toObject().value("result"));
    } else {
        Fail(id, -32602, QString("agent.json has no answer to %1").arg(method));
    }
}

}  // namespace

int main(int argc, char** argv) {
    int lingerMs = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--crash-on-start") {
            return 3;
        }
        if (arg == "--linger-ms" && i + 1 < argc) {
            lingerMs = std::atoi(argv[++i]);
        }
    }
    QJsonValue lastWord = QJsonValue::Undefined;
    for (;;) {
        const QJsonObject message = ReadMessage();
        if (message.isEmpty()) {
            break;
        }
        if (!message.contains("method") || !message.contains("id")) {
            // An answer, or a notification.
            Received().append(message);
            continue;
        }
        const QJsonValue id = message.value("id");
        const QString method = message.value("method").toString();
        if (method.startsWith("agent.")) {
            AnswerAgent(id, method, message.value("params").toObject());
            continue;
        }
        if (method != "commands.run") {
            Fail(id, -32601, "Method not found");
            continue;
        }
        const QJsonObject params = message.value("params").toObject();
        Run(id, params.value("command").toString(), params.value("args"),
            lastWord);
    }
    if (!lastWord.isUndefined()) {
        Answer(lastWord, "last word");
    }
    WriteStderr(StderrAtClose());
    if (lingerMs >= 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(lingerMs));
    }
    return 0;
}
