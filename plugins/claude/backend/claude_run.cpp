#include "claude/backend/claude_run.hpp"

#include <QRegularExpression>
#include <QString>

#include <utility>

#include "common/backend_process.hpp"

namespace roost::claude {

namespace {

// A line that is a warning: "warn:" or "warning:" first, in any case. A line
// that only mentions the word, as in a session name, is not.
bool IsWarning(const QString& line) {
    static const QRegularExpression WARNING(
        QStringLiteral("^warn(ing)?\\s*:"),
        QRegularExpression::CaseInsensitiveOption);
    return WARNING.match(line).hasMatch();
}

// The first line of the text that has words and is no warning, trimmed.
QString FirstReason(const QByteArray& text) {
    const QStringList lines = QString::fromUtf8(text).split(u'\n');
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (!line.isEmpty() && !IsWarning(line)) {
            return line;
        }
    }
    return {};
}

}  // namespace

QString FailureReason(const RunOutput& output, const QString& verb) {
    QString reason = FirstReason(output.StandardError);
    if (reason.isEmpty()) {
        reason = FirstReason(output.StandardOutput);
    }
    if (reason.isEmpty()) {
        reason = QStringLiteral("claude %1 exited with code %2")
                     .arg(verb)
                     .arg(output.ExitCode);
    }
    return reason;
}

ClaudeRun::ClaudeRun(RunRequest request, QObject* parent)
    : QObject(parent), Request_(std::move(request)) {
    TimeoutTimer_.setSingleShot(true);
}

ClaudeRun::~ClaudeRun() {
    if (Started_ && !Finished_) {
        Process_.disconnect(this);
        plugin::StopRun(Process_);
        Finished_ = true;
        Promise_.addResult(std::unexpected(
            QStringLiteral("the adapter stopped before %1 %2 finished")
                .arg(Request_.Name, VerbOf())));
        Promise_.finish();
    }
}

QFuture<RunResult> ClaudeRun::Start() {
    Q_ASSERT(!Started_);
    Started_ = true;
    const QString verb = VerbOf();
    QFuture<RunResult> future = Promise_.future();
    Promise_.start();

    Process_.setProgram(Request_.Program);
    Process_.setArguments(Request_.Args);
    // Without a directory of its own, from the home directory, not the plugin
    // directory the backend starts in: claude takes it for a project.
    const QString directory = Request_.WorkingDirectory.isEmpty()
                                  ? plugin::HomeDirectory()
                                  : Request_.WorkingDirectory;
    if (!directory.isEmpty()) {
        Process_.setWorkingDirectory(directory);
    }
    if (Request_.Environment) {
        Process_.setProcessEnvironment(*Request_.Environment);
    }
    if (!Request_.Input) {
        Process_.setStandardInputFile(QProcess::nullDevice());
    }
    // Default signal handlers. The session, a group of its own to kill on a
    // timeout, is made by Lifeline_.Arm, which also makes claude die with the
    // adapter, however that ends.
    Process_.setUnixProcessParameters(
        QProcess::UnixProcessFlag::ResetSignalHandlers);

    const QString& name = Request_.Name;
    connect(&Process_, &QProcess::errorOccurred, this,
            [this, verb, name](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    Finish(std::unexpected(
                        QStringLiteral("cannot run %1 %2: %3")
                            .arg(name, verb, Process_.errorString())));
                }
            });
    connect(
        &Process_, &QProcess::finished, this,
        [this, verb, name](int code, QProcess::ExitStatus status) {
            if (status != QProcess::NormalExit) {
                Finish(std::unexpected(
                    QStringLiteral("%1 %2 crashed").arg(name, verb)));
                return;
            }
            Finish(RunOutput{.ExitCode = code,
                             .StandardOutput = Process_.readAllStandardOutput(),
                             .StandardError = Process_.readAllStandardError()});
        });
    if (Request_.MaxOutput > 0) {
        // Both channels: QProcess keeps everything a program prints until it
        // is read, and a stderr flood would grow until the timeout.
        const auto check = [this, verb,
                            name](QProcess::ProcessChannel channel) {
            Process_.setReadChannel(channel);
            const qint64 buffered = Process_.bytesAvailable();
            Process_.setReadChannel(QProcess::StandardOutput);
            if (buffered > Request_.MaxOutput) {
                Finish(std::unexpected(
                    QStringLiteral("%1 %2 printed more than %3 bytes")
                        .arg(name, verb)
                        .arg(Request_.MaxOutput)));
            }
        };
        connect(&Process_, &QProcess::readyReadStandardOutput, this,
                [check] { check(QProcess::StandardOutput); });
        connect(&Process_, &QProcess::readyReadStandardError, this,
                [check] { check(QProcess::StandardError); });
    }
    connect(&TimeoutTimer_, &QTimer::timeout, this, [this, verb, name] {
        Finish(std::unexpected(QStringLiteral("%1 %2 did not finish in %3 ms")
                                   .arg(name, verb)
                                   .arg(Request_.Timeout.count())));
    });
    if (const auto armed = Lifeline_.Arm(Process_); !armed) {
        Finish(std::unexpected(
            QStringLiteral("no pipe for the lifeline of %1 %2: %3")
                .arg(name, verb, armed.error())));
        return future;
    }
    TimeoutTimer_.start(Request_.Timeout);
    Process_.start();
    if (Request_.Input && Process_.state() != QProcess::NotRunning) {
        Process_.write(*Request_.Input);
        Process_.closeWriteChannel();
    }
    return future;
}

void ClaudeRun::Finish(RunResult result) {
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

}  // namespace roost::claude
