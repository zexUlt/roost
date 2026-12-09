#pragma once

#include <QByteArray>
#include <QFuture>
#include <QObject>
#include <QProcess>
#include <QPromise>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <expected>

namespace roost::pulls {

struct RunRequest {
    QString Program;
    QStringList Args;
    QString WorkingDirectory;
    // A run that takes longer is killed and counts as failed.
    std::chrono::milliseconds Timeout{30'000};
};

// What a run that ended on its own printed. A non-zero ExitCode is not an
// error of the run: the caller decides what it means.
struct RunOutput {
    int ExitCode = 0;
    QByteArray StandardOutput;
    QByteArray StandardError;
};

// A run that did not end with an exit code carries why, in one line.
using RunResult = std::expected<RunOutput, QString>;

// One run of a program to the end, in a group of its own with default signal
// handlers and no stdin, so that a hung `gh` and what it started die with the
// timeout. Start it once. The run deletes itself once it has ended; deleting it
// while it runs kills the program and fails the future.
class ProgramRun : public QObject {
    Q_OBJECT

public:
    explicit ProgramRun(RunRequest request, QObject* parent = nullptr);
    ~ProgramRun() override;

    ProgramRun(const ProgramRun&) = delete;
    ProgramRun& operator=(const ProgramRun&) = delete;

    QFuture<RunResult> Start();

private:
    // Exactly one call ends the run; the process is gone after it.
    void Finish(RunResult result);

    RunRequest Request_;
    QPromise<RunResult> Promise_;
    QProcess Process_;
    QTimer TimeoutTimer_;
    bool Started_ = false;
    bool Finished_ = false;
};

}  // namespace roost::pulls
