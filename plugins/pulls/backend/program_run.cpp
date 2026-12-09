#include "pulls/backend/program_run.hpp"

#include <QProcessEnvironment>

#include <utility>

#include "common/backend_process.hpp"

namespace roost::pulls {

ProgramRun::ProgramRun(RunRequest request, QObject* parent)
    : QObject(parent), Request_(std::move(request)) {
    TimeoutTimer_.setSingleShot(true);
}

ProgramRun::~ProgramRun() {
    if (Started_ && !Finished_) {
        Process_.disconnect(this);
        plugin::StopRun(Process_);
        Finished_ = true;
        Promise_.addResult(std::unexpected(
            QStringLiteral("the backend stopped before %1 finished")
                .arg(Request_.Program)));
        Promise_.finish();
    }
}

QFuture<RunResult> ProgramRun::Start() {
    Q_ASSERT(!Started_);
    Started_ = true;
    QFuture<RunResult> future = Promise_.future();
    Promise_.start();

    Process_.setProgram(Request_.Program);
    Process_.setArguments(Request_.Args);
    if (!Request_.WorkingDirectory.isEmpty()) {
        Process_.setWorkingDirectory(Request_.WorkingDirectory);
    }
    // Nothing that asks a question or pages: git and gh run for no one.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("GIT_TERMINAL_PROMPT"),
                       QStringLiteral("0"));
    environment.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"),
                       QStringLiteral("0"));
    environment.insert(QStringLiteral("GH_PROMPT_DISABLED"),
                       QStringLiteral("1"));
    environment.insert(QStringLiteral("GH_NO_UPDATE_NOTIFIER"),
                       QStringLiteral("1"));
    environment.insert(QStringLiteral("GH_PAGER"), QStringLiteral("cat"));
    environment.insert(QStringLiteral("NO_COLOR"), QStringLiteral("1"));
    Process_.setProcessEnvironment(environment);
    Process_.setStandardInputFile(QProcess::nullDevice());
    Process_.setUnixProcessParameters(
        QProcess::UnixProcessFlag::CreateNewSession |
        QProcess::UnixProcessFlag::ResetSignalHandlers);

    const QString name = Request_.Program;
    connect(
        &Process_, &QProcess::errorOccurred, this,
        [this, name](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                Finish(std::unexpected(QStringLiteral("cannot run %1: %2")
                                           .arg(name, Process_.errorString())));
            }
        });
    connect(
        &Process_, &QProcess::finished, this,
        [this, name](int code, QProcess::ExitStatus status) {
            if (status != QProcess::NormalExit) {
                Finish(std::unexpected(QStringLiteral("%1 crashed").arg(name)));
                return;
            }
            Finish(RunOutput{.ExitCode = code,
                             .StandardOutput = Process_.readAllStandardOutput(),
                             .StandardError = Process_.readAllStandardError()});
        });
    connect(&TimeoutTimer_, &QTimer::timeout, this, [this, name] {
        Finish(std::unexpected(QStringLiteral("%1 did not finish in %2 ms")
                                   .arg(name)
                                   .arg(Request_.Timeout.count())));
    });
    TimeoutTimer_.start(Request_.Timeout);
    Process_.start();
    return future;
}

void ProgramRun::Finish(RunResult result) {
    if (Finished_) {
        return;
    }
    Finished_ = true;
    TimeoutTimer_.stop();
    Process_.disconnect(this);
    plugin::StopRun(Process_);
    Promise_.addResult(std::move(result));
    Promise_.finish();
    deleteLater();
}

}  // namespace roost::pulls
