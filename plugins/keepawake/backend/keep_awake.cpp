#include "keepawake/backend/keep_awake.hpp"

#include <QJsonArray>
#include <QJsonDocument>

#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <utility>

#include "common/backend_process.hpp"

namespace roost::keepawake {

namespace {

const QString PLUGIN = QStringLiteral("keepawake");

// One line on stderr with the prefix "<4>" (warning), which roostd logs as a
// warning of the plugin.
void Warn(const QString& message) {
    const QByteArray line = message.toUtf8();
    std::fprintf(stderr, "<4>keepawake: %s\n", line.constData());
    std::fflush(stderr);
}

QString ReasonOf(const QJsonObject& response) {
    return response.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("message"))
        .toString();
}

}  // namespace

KeepAwake::KeepAwake(Send send, QObject* parent)
    : QObject(parent), Send_(std::move(send)) {}

KeepAwake::~KeepAwake() { StopHold(); }

void KeepAwake::Start() {
    // Subscribed before the document is read: a change between the two is
    // seen as an event, and the later of the two wins.
    for (const QString& pattern :
         {QStringLiteral("session.*"), QStringLiteral("store.changed")}) {
        SendRequest(QStringLiteral("bus.subscribe"),
                    QJsonObject{{QStringLiteral("pattern"), pattern}},
                    [pattern](const QJsonObject& response) {
                        if (response.contains(QStringLiteral("error"))) {
                            Warn(QStringLiteral("cannot subscribe to %1: %2")
                                     .arg(pattern, ReasonOf(response)));
                        }
                    });
    }
    SendRequest(QStringLiteral("store.get"), QJsonObject{},
                [this](const QJsonObject& response) {
                    const QJsonValue document =
                        response.value(QStringLiteral("result"))
                            .toObject()
                            .value(QStringLiteral("document"));
                    if (document.isObject()) {
                        ApplyDocument(document.toObject());
                    } else {
                        Warn(QStringLiteral("cannot read the document: %1")
                                 .arg(ReasonOf(response)));
                    }
                });
}

QFuture<QByteArray> KeepAwake::Handle(QByteArrayView message) {
    const QJsonDocument parsed = QJsonDocument::fromJson(message.toByteArray());
    if (parsed.isObject()) {
        const QJsonObject object = parsed.object();
        const bool hasId = object.contains(QStringLiteral("id"));
        const QJsonValue method = object.value(QStringLiteral("method"));
        if (!method.isString() && hasId) {
            const auto id =
                plugin::jsonrpc::ToInteger(object.value(QStringLiteral("id")));
            const auto pending = id ? Pending_.find(*id) : Pending_.end();
            if (pending != Pending_.end()) {
                const Answer answer = std::move(pending->second);
                Pending_.erase(pending);
                answer(object);
            }
            return QtFuture::makeReadyValueFuture(QByteArray());
        }
        if (!hasId && method.toString() == QStringLiteral("bus.event")) {
            OnBusEvent(object.value(QStringLiteral("params")).toObject());
            return QtFuture::makeReadyValueFuture(QByteArray());
        }
    }
    return Dispatcher_.Handle(message);
}

void KeepAwake::SendRequest(const QString& method, const QJsonValue& params,
                            Answer answer) {
    const qint64 id = NextId_++;
    Pending_.emplace(id, std::move(answer));
    Send_(QJsonDocument(QJsonObject{
                            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("id"), id},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), params},
                        })
              .toJson(QJsonDocument::Compact));
}

void KeepAwake::OnBusEvent(const QJsonObject& params) {
    const QString name = params.value(QStringLiteral("name")).toString();
    const QJsonObject payload =
        params.value(QStringLiteral("payload")).toObject();
    if (name == QStringLiteral("session.stateChanged") ||
        name == QStringLiteral("session.removed") ||
        name == QStringLiteral("session.adapterStarted")) {
        Refresh();
    } else if (name == QStringLiteral("store.changed") &&
               payload.value(QStringLiteral("plugin")).toString() == PLUGIN) {
        ApplyDocument(payload.value(QStringLiteral("document")).toObject());
    }
}

void KeepAwake::ApplyDocument(const QJsonObject& document) {
    const QJsonValue enabled = document.value(QStringLiteral("settings"))
                                   .toObject()
                                   .value(QStringLiteral("enabled"));
    const bool on = enabled.isBool() && enabled.toBool();
    // The first document counts as a change: the list is asked once.
    if (on != Enabled_ || !Published_) {
        Enabled_ = on;
        Refresh();
    }
}

void KeepAwake::Refresh() {
    ++ListGeneration_;
    // An event is a new try for a hold that ended by itself.
    Failed_ = false;
    if (!Enabled_) {
        Working_ = 0;
        Evaluate();
        return;
    }
    SendRequest(
        QStringLiteral("sessions.list"), QJsonObject{},
        [this, generation = ListGeneration_](const QJsonObject& response) {
            if (generation != ListGeneration_) {
                return;
            }
            const QJsonValue sessions = response.value(QStringLiteral("result"))
                                            .toObject()
                                            .value(QStringLiteral("sessions"));
            if (!sessions.isArray()) {
                Warn(QStringLiteral("cannot read the sessions: %1")
                         .arg(ReasonOf(response)));
                return;
            }
            Working_ = 0;
            for (const QJsonValue& session : sessions.toArray()) {
                if (session.toObject()
                        .value(QStringLiteral("state"))
                        .toString() == QStringLiteral("working")) {
                    ++Working_;
                }
            }
            Evaluate();
        });
}

void KeepAwake::Evaluate() {
    const bool wanted = Enabled_ && Working_ > 0;
    if (wanted && !Hold_ && !Failed_) {
        StartHold();
    } else if (!wanted && Hold_) {
        StopHold();
    }
    const bool holding = Hold_ != nullptr;
    // For the log, and a barrier for a test: one line for each stock-taking.
    std::fprintf(stderr, "keepawake: enabled=%d working=%d holding=%d\n",
                 Enabled_, Working_, holding);
    std::fflush(stderr);
    if (Published_ != holding) {
        Published_ = holding;
        SendRequest(
            QStringLiteral("store.patch"),
            QJsonObject{{QStringLiteral("patch"),
                         QJsonObject{{QStringLiteral("state"),
                                      QJsonObject{{QStringLiteral("holding"),
                                                   holding}}}}}},
            [](const QJsonObject& response) {
                if (response.contains(QStringLiteral("error"))) {
                    Warn(QStringLiteral("cannot write the state: %1")
                             .arg(ReasonOf(response)));
                }
            });
    }
}

void KeepAwake::StartHold() {
    if (const auto opened = Lifeline_.Open(); !opened) {
        Warn(QStringLiteral("no pipe for the lifeline of the hold: %1")
                 .arg(opened.error()));
        return;
    }
    auto hold = std::make_unique<QProcess>();
#ifdef Q_OS_MACOS
    // Idle sleep, not display sleep; also ends with roostd, its parent.
    hold->setProgram(QStringLiteral("caffeinate"));
    hold->setArguments({QStringLiteral("-i"), QStringLiteral("-w"),
                        QString::number(::getppid())});
#else
    hold->setProgram(QStringLiteral("systemd-inhibit"));
    hold->setArguments({QStringLiteral("--what=sleep"),
                        QStringLiteral("--why=roost: sessions working"),
                        QStringLiteral("sleep"), QStringLiteral("infinity")});
#endif
    if (const QString home = plugin::HomeDirectory(); !home.isEmpty()) {
        hold->setWorkingDirectory(home);
    }
    hold->setStandardOutputFile(QProcess::nullDevice());
    hold->setStandardErrorFile(QProcess::nullDevice());
    // Default signal handlers, as roostd gives its backends; the session is
    // made in the modifier, as the commands of the notifications do, so that
    // the group is the process and all it forked.
    hold->setUnixProcessParameters(
        QProcess::UnixProcessFlag::ResetSignalHandlers);
    QProcess* process = hold.get();
    hold->setChildProcessModifier([process, readEnd = Lifeline_.ReadEnd(),
                                   writeEnd = Lifeline_.WriteEnd()] {
        if (::setsid() == -1) {
            process->failChildProcessModifier("setsid", errno);
        }
        if (!plugin::ChildLifeline::Guard(readEnd, writeEnd)) {
            process->failChildProcessModifier("fork of the watchdog", errno);
        }
        // The watchdog has its own copy; this one would keep the pipe open.
        ::close(writeEnd);
    });
    const auto ended = [this, process](const QString& why) {
        if (Hold_.get() != process) {
            return;
        }
        Warn(QStringLiteral("the hold ended: %1").arg(why));
        Lifeline_.Close();
        Failed_ = true;
        Hold_.release()->deleteLater();
        Evaluate();
    };
    connect(process, &QProcess::errorOccurred, this,
            [ended, process](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    ended(process->errorString());
                }
            });
    connect(process, &QProcess::finished, this,
            [ended](int exitCode, QProcess::ExitStatus) {
                ended(QStringLiteral("exit code %1").arg(exitCode));
            });
    Hold_ = std::move(hold);
    process->start();
}

void KeepAwake::StopHold() {
    if (!Hold_) {
        return;
    }
    // Disconnected: the end is no news, it was asked for.
    Hold_->disconnect(this);
    plugin::StopRun(*Hold_);
    Hold_.reset();
    Lifeline_.Close();
}

}  // namespace roost::keepawake
