#include "claude/backend/acp_reader.hpp"

#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <utility>

#include "claude/backend/chat_items.hpp"
#include "common/backend_process.hpp"
#include "common/json_rpc.hpp"

namespace roost::claude {

namespace {

constexpr int METHOD_NOT_FOUND = -32601;
constexpr qsizetype MAX_SEEN_STDERR = 64;
// A line of stderr is held up to this, then cut and a new one starts; and
// logged up to the second number.
constexpr qsizetype MAX_STDERR_LINE = 64 * 1024;
constexpr qsizetype MAX_LOGGED_STDERR = 2048;

QString Key(const char* text) { return QString::fromLatin1(text); }

QString HowLong(std::chrono::milliseconds timeout) {
    return timeout.count() % 1000 == 0
               ? QStringLiteral("%1 s").arg(timeout.count() / 1000)
               : QStringLiteral("%1 ms").arg(timeout.count());
}

AcpRead Failure(AcpRead::EKind kind, const QString& problem) {
    AcpRead read;
    read.Kind = kind;
    read.Problem = problem;
    return read;
}

}  // namespace

AcpReader::AcpReader(StartSource source, Options options, QObject* parent)
    : QObject(parent), Source_(std::move(source)), Options_(options) {
    Timer_.setSingleShot(true);
    connect(&Timer_, &QTimer::timeout, this, &AcpReader::OnTimeout);
}

AcpReader::~AcpReader() {
    // The owner is going: nothing is told.
    disconnect();
    Kill(false);
}

qint64 AcpReader::Request(const QString& method, const QJsonObject& params,
                          Answer answer) {
    if (!Initialized()) {
        return 0;
    }
    const qint64 id = NextId_++;
    if (answer) {
        Pending_.emplace(id, std::move(answer));
    }
    Write(QJsonObject{{Key("jsonrpc"), Key("2.0")},
                      {Key("id"), id},
                      {Key("method"), method},
                      {Key("params"), params}});
    return id;
}

void AcpReader::Read(const QString& sessionId, Queued queued, Done done) {
    Queue_.push_back({.SessionId = sessionId,
                      .Callback = std::move(done),
                      .Prompts = std::move(queued),
                      .FromStart = true});
    Pump();
}

void AcpReader::Forget(const QString& sessionId) {
    Cursors_.remove(sessionId);
    for (auto it = Queue_.begin(); it != Queue_.end();) {
        if (it->SessionId != sessionId) {
            ++it;
        } else if (State_ == EState::Reading && it == Queue_.begin()) {
            // Going: its answer is read and dropped.
            it->Callback = {};
            ++it;
        } else {
            it = Queue_.erase(it);
        }
    }
}

void AcpReader::Stop() {
    if (Process_) {
        emit Stopping();
    }
    Kill(false);
    Queue_.clear();
    Cursors_.clear();
    Failures_ = 0;
}

void AcpReader::Kill(bool unexpected) {
    const bool had = Process_ != nullptr;
    Pending_.clear();
    Timer_.stop();
    Buffer_.clear();
    State_ = EState::Stopped;
    if (Process_) {
        Process_->disconnect(this);
        plugin::StopRun(*Process_);
        // Kill may run from a signal of this very process.
        Process_.release()->deleteLater();
    }
    Updates_.clear();
    List_.reset();
    Lifeline_.reset();
    if (had) {
        emit Exited(unexpected);
    }
}

void AcpReader::GiveUp(const QString& problem, bool beforeAnswer) {
    Stop();
    emit Failed(problem, beforeAnswer);
}

bool AcpReader::CountFailure() { return ++Failures_ >= Options_.MaxFailures; }

void AcpReader::Pump() {
    if (State_ == EState::Starting || State_ == EState::Reading ||
        Queue_.empty()) {
        return;
    }
    if (State_ == EState::Stopped) {
        StartProcess();
        return;
    }
    SendRead();
}

void AcpReader::StartProcess() {
    const std::optional<AcpStart> start = Source_();
    if (!start) {
        // The reading is not ready: nobody is waiting for these.
        Queue_.clear();
        return;
    }
    Version_ = start->Version;
    LastStderr_.clear();
    StderrPartial_.clear();
    SeenStderr_.clear();
    StderrCapped_ = false;
    Process_ = std::make_unique<QProcess>();
    Lifeline_ = std::make_unique<plugin::ChildLifeline>();
    Process_->setProgram(start->Program);
    Process_->setProcessEnvironment(start->Environment);
    if (const QString home = plugin::HomeDirectory(); !home.isEmpty()) {
        Process_->setWorkingDirectory(home);
    }
    Process_->setUnixProcessParameters(
        QProcess::UnixProcessFlag::ResetSignalHandlers);
    connect(Process_.get(), &QProcess::readyReadStandardOutput, this,
            &AcpReader::OnOutput);
    connect(Process_.get(), &QProcess::readyReadStandardError, this,
            [this] { OnStderr(false); });
    connect(Process_.get(), &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    OnExited(QStringLiteral("cannot start: %1")
                                 .arg(Process_->errorString()));
                }
            });
    connect(Process_.get(), &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus status) {
                OnExited(status == QProcess::NormalExit
                             ? QStringLiteral("exit code %1").arg(code)
                             : QStringLiteral("crashed"));
            });
    if (const auto armed = Lifeline_->Arm(*Process_); !armed) {
        GiveUp(QStringLiteral("no pipe for the lifeline of the Claude ACP "
                              "adapter: %1")
                   .arg(armed.error()),
               false);
        return;
    }
    State_ = EState::Starting;
    Timer_.start(Options_.Timeout);
    Process_->start();
    // A start that failed has run OnExited, which stopped the reader.
    if (State_ != EState::Starting) {
        return;
    }
    InitializeId_ = NextId_++;
    Write(QJsonObject{
        {Key("jsonrpc"), Key("2.0")},
        {Key("id"), InitializeId_},
        {Key("method"), Key("initialize")},
        {Key("params"),
         QJsonObject{
             {Key("protocolVersion"), 1},
             {Key("clientCapabilities"),
              QJsonObject{{Key("session"),
                           QJsonObject{{Key("cursors"), QJsonObject{}}}}}}}},
    });
}

void AcpReader::OnStderr(bool last) {
    const auto log = [this](const QByteArray& raw) {
        QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty()) {
            return;
        }
        if (line.size() > MAX_LOGGED_STDERR) {
            line = line.left(MAX_LOGGED_STDERR) + QChar(0x2026);
        }
        LastStderr_ = line;
        if (!Options_.StderrAsInfo) {
            qDebug("%s: %s", Options_.LogName, qUtf8Printable(line));
        } else if (!StderrCapped_ && !SeenStderr_.contains(line)) {
            if (SeenStderr_.size() >= MAX_SEEN_STDERR) {
                StderrCapped_ = true;
                qInfo("%s: further stderr lines of this process are not logged",
                      Options_.LogName);
            } else {
                SeenStderr_.insert(line);
                qInfo("%s: %s", Options_.LogName, qUtf8Printable(line));
            }
        }
    };
    // A chunk may end inside a line: the rest of it waits for its newline (or
    // for the end of the process). Only the new bytes are scanned, and a line
    // that grows past MAX_STDERR_LINE is cut there: what is held stays bounded.
    const QByteArray chunk = Process_->readAllStandardError();
    qsizetype from = 0;
    while (from < chunk.size()) {
        const qsizetype newline = chunk.indexOf('\n', from);
        const qsizetype end = newline < 0 ? chunk.size() : newline;
        while (from < end) {
            const qsizetype take =
                std::min(end - from, MAX_STDERR_LINE - StderrPartial_.size());
            StderrPartial_.append(chunk.constData() + from, take);
            from += take;
            if (StderrPartial_.size() >= MAX_STDERR_LINE) {
                log(std::exchange(StderrPartial_, {}));
            }
        }
        if (newline < 0) {
            break;
        }
        log(std::exchange(StderrPartial_, {}));
        from = newline + 1;
    }
    if (last) {
        log(std::exchange(StderrPartial_, {}));
    }
}

void AcpReader::SendRead() {
    Entry& entry = Queue_.front();
    const QString cursor = Cursors_.value(entry.SessionId);
    entry.FromStart = cursor.isEmpty();
    QJsonObject replayFrom{
        {Key("type"), entry.FromStart ? Key("start") : Key("cursor")}};
    if (!entry.FromStart) {
        replayFrom.insert(Key("cursorId"), cursor);
    }
    ReadId_ = NextId_++;
    Updates_.clear();
    List_ = entry.FromStart ? std::make_unique<ChatList>() : nullptr;
    if (List_ && entry.Prompts) {
        List_->SetQueued(entry.Prompts());
    }
    State_ = EState::Reading;
    Timer_.start(Options_.Timeout);
    Write(QJsonObject{
        {Key("jsonrpc"), Key("2.0")},
        {Key("id"), ReadId_},
        {Key("method"), Key("_session/read")},
        {Key("params"), QJsonObject{{Key("sessionId"), entry.SessionId},
                                    {Key("replayFrom"), replayFrom}}},
    });
}

void AcpReader::Write(const QJsonObject& message) {
    Process_->write(QJsonDocument(message).toJson(QJsonDocument::Compact) +
                    '\n');
}

void AcpReader::OnOutput() {
    Buffer_.append(Process_->readAllStandardOutput());
    // Lines are handled one by one: a handler may stop the reader.
    while (Process_) {
        const qsizetype end = Buffer_.indexOf('\n');
        if (end < 0 ? Buffer_.size() > MAX_LINE_LENGTH
                    : end > MAX_LINE_LENGTH) {
            const QString problem =
                QStringLiteral("an update is larger than 16 MiB");
            const bool reading = State_ == EState::Reading;
            Kill(true);
            if (reading) {
                // Not a crash of the adapter: it is started again by the next
                // read.
                Finish(Failure(AcpRead::EKind::TooLarge, problem));
            } else {
                GiveUp(problem, true);
            }
            return;
        }
        if (end < 0) {
            return;
        }
        const QByteArray line = Buffer_.left(end);
        Buffer_.remove(0, end + 1);
        OnLine(line);
    }
}

void AcpReader::OnLine(const QByteArray& line) {
    const Line parsed = ParseLine(line);
    switch (parsed.Kind) {
        case Line::EKind::Update:
            if (State_ == EState::Reading &&
                parsed.SessionId == Queue_.front().SessionId) {
                if (List_) {
                    List_->Apply(parsed.Update);
                } else {
                    Updates_.push_back(parsed.Update);
                }
            } else if (parsed.Update.value(Key("sessionUpdate")).toString() ==
                       QStringLiteral("available_commands_update")) {
                // The adapter of a live session (the service one) tells its
                // commands; a read never gets this.
                emit Notification(QStringLiteral("session/update"),
                                  {{Key("sessionId"), parsed.SessionId},
                                   {Key("update"), parsed.Update}});
            }
            return;
        case Line::EKind::Response: {
            const QJsonObject response = QJsonDocument::fromJson(line).object();
            const auto id = plugin::jsonrpc::ToInteger(response.value("id"));
            if (id && Pending_.contains(*id)) {
                // Taken out first: the answer may Stop the reader.
                Answer answer = std::move(Pending_.at(*id));
                Pending_.erase(*id);
                answer(response);
            } else if (id && State_ == EState::Starting &&
                       *id == InitializeId_) {
                OnInitialized(response);
            } else if (id && State_ == EState::Reading && *id == ReadId_) {
                OnReadResponse(response);
            }
            return;
        }
        case Line::EKind::Malformed:
            if (!std::exchange(MalformedLogged_, true)) {
                qWarning("%s: a line of stdout is no JSON object",
                         Options_.LogName);
            }
            return;
        case Line::EKind::Other: {
            // A request of the adapter to the client: none is served.
            const QJsonObject message = QJsonDocument::fromJson(line).object();
            if (message.contains(Key("method")) &&
                !message.contains(Key("id"))) {
                emit Notification(message.value(Key("method")).toString(),
                                  message.value(Key("params")).toObject());
            } else if (message.contains(Key("method")) &&
                       message.contains(Key("id"))) {
                Write(
                    {{Key("jsonrpc"), Key("2.0")},
                     {Key("id"), message.value(Key("id"))},
                     {Key("error"),
                      QJsonObject{{Key("code"), METHOD_NOT_FOUND},
                                  {Key("message"), Key("Method not found")}}}});
            }
            return;
        }
    }
}

void AcpReader::OnInitialized(const QJsonObject& response) {
    const bool supported = response.value(Key("result"))
                               .toObject()
                               .value(Key("_meta"))
                               .toObject()
                               .value(Key("sessionRead"))
                               .toObject()
                               .value(Key("supported"))
                               .toBool();
    if (!supported) {
        GiveUp(QStringLiteral("Claude ACP adapter %1 cannot read sessions")
                   .arg(Version_),
               false);
        return;
    }
    Timer_.stop();
    QuotaAdvertised_ = response.value(Key("result"))
                           .toObject()
                           .value(Key("agentCapabilities"))
                           .toObject()
                           .value(Key("quota"))
                           .isObject();
    State_ = EState::Idle;
    emit Answered();
    Pump();
}

void AcpReader::OnReadResponse(const QJsonObject& response) {
    Timer_.stop();
    Failures_ = 0;
    Entry& entry = Queue_.front();
    const QJsonObject error = response.value(Key("error")).toObject();
    if (error.isEmpty()) {
        AcpRead result;
        result.FromStart = entry.FromStart;
        result.Updates = std::move(Updates_);
        Updates_.clear();
        result.List = std::move(List_);
        const QString cursor = response.value(Key("result"))
                                   .toObject()
                                   .value(Key("cursorId"))
                                   .toString();
        if (entry.Callback) {
            // `{}` has no cursor: the next read starts over.
            if (cursor.isEmpty()) {
                Cursors_.remove(entry.SessionId);
            } else {
                Cursors_.insert(entry.SessionId, cursor);
            }
        }
        Finish(std::move(result));
        return;
    }
    Updates_.clear();
    List_.reset();
    const int code = error.value(Key("code")).toInt();
    const QJsonObject data = error.value(Key("data")).toObject();
    const QString reason = data.value(Key("reason")).toString();
    const QString message = error.value(Key("message")).toString();
    if (code == -32602 && reason == QStringLiteral("invalid_cursor") &&
        !entry.FromStart) {
        // Again from the start, in the same place of the queue.
        Cursors_.remove(entry.SessionId);
        State_ = EState::Idle;
        Pump();
        return;
    }
    if (code == -32002) {
        // The file is gone: whatever the cursor pointed into is not there.
        Cursors_.remove(entry.SessionId);
        Finish(Failure(AcpRead::EKind::NoFile, {}));
    } else if (reason == QStringLiteral("history_read_failed")) {
        Finish(Failure(AcpRead::EKind::Problem, message));
    } else if (data.value(Key("retryable")).toBool()) {
        Finish(Failure(AcpRead::EKind::Retry, {}));
    } else {
        Finish(Failure(
            AcpRead::EKind::Problem,
            message.isEmpty()
                ? QStringLiteral("_session/read failed with %1").arg(code)
                : message));
    }
}

void AcpReader::Finish(AcpRead result) {
    Timer_.stop();
    Entry entry = std::move(Queue_.front());
    Queue_.pop_front();
    State_ = Process_ ? EState::Idle : EState::Stopped;
    if (entry.Callback) {
        entry.Callback(std::move(result));
    }
    Pump();
}

void AcpReader::OnExited(const QString& how) {
    if (!Process_) {
        return;
    }
    // What the adapter wrote last is the reason, if it wrote anything.
    OnStderr(true);
    const QString& last = LastStderr_;
    const QString problem =
        last.isEmpty() ? QStringLiteral("Claude ACP adapter: %1").arg(how)
                       : last;
    const EState was = State_;
    Kill(true);
    if (was == EState::Starting) {
        GiveUp(problem, true);
    } else if (was == EState::Reading) {
        if (CountFailure()) {
            GiveUp(problem, false);
        } else {
            // The same read, on a new process.
            Pump();
        }
    }
}

void AcpReader::OnTimeout() {
    const QString problem =
        QStringLiteral("Claude ACP adapter did not answer in %1")
            .arg(HowLong(Options_.Timeout));
    const EState was = State_;
    const bool giveUp = CountFailure();
    if (was == EState::Starting && !giveUp) {
        emit StartTimedOut(problem);
    }
    Kill(true);
    if (giveUp) {
        GiveUp(problem, was == EState::Starting);
    } else if (was == EState::Reading) {
        Finish(Failure(AcpRead::EKind::Timeout, problem));
    } else {
        Pump();
    }
}

}  // namespace roost::claude
