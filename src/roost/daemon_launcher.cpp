#include "roost/daemon_launcher.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QLockFile>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QtLogging>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

#include "core/protocol.hpp"

namespace roost {

namespace {
constexpr int STOP_POLL_MS = 50;
// How much of the end of what a start added to the start log is read.
constexpr qint64 MAX_REASON_BYTES = 64LL * 1024;
// The most of a line that goes into the banner.
constexpr qsizetype MAX_REASON_CHARS = 1000;

// Whether `path` opens for appending as a regular file of this user, not
// through a link; `flags` may add O_CREAT.
bool OpensOwnFile(const QString& path, int flags) {
    const int fd = ::open(
        QFile::encodeName(path).constData(),
        O_WRONLY | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | flags,
        S_IRUSR | S_IWUSR);
    if (fd < 0) {
        return false;
    }
    struct stat info{};
    const bool own = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
                     info.st_uid == ::geteuid();
    ::close(fd);
    return own;
}

// Whether the directory of `path` is this user's; made if only it is missing,
// as roostd makes it.
bool InOwnDirectory(const QString& path) {
    const QByteArray directory =
        QFile::encodeName(QFileInfo(path).absolutePath());
    ::mkdir(directory.constData(), S_IRWXU);
    struct stat info{};
    return ::lstat(directory.constData(), &info) == 0 &&
           S_ISDIR(info.st_mode) && info.st_uid == ::geteuid();
}
}  // namespace

DaemonLauncher::Command DaemonLauncher::DefaultCommand(
    const QString& socketPath) {
    return CommandFor(socketPath, qEnvironmentVariable("APPIMAGE"),
                      qEnvironmentVariable("APPDIR"),
                      QCoreApplication::applicationDirPath());
}

DaemonLauncher::Command DaemonLauncher::CommandFor(
    const QString& socketPath, const QString& appImage, const QString& appDir,
    const QString& executableDir) {
    const QString dir = protocol::LogDirectory(socketPath);
    const QString log = dir + u'/' + protocol::DAEMON_LOG_FILE;
    const QString startLog = dir + QStringLiteral("/roostd.start.log");
    // An APPIMAGE of another app's environment does not count: this
    // executable has to be inside the APPDIR of the running AppImage. An
    // extracted AppDir has no APPIMAGE: its sibling roostd is the one.
    if (!appImage.isEmpty() &&
        LoginEnvironment::InAppImage(appDir, executableDir)) {
        return {appImage, {QStringLiteral("--roostd"), "--log", log}, startLog};
    }
    return {executableDir + QStringLiteral("/roostd"),
            {QStringLiteral("--log"), log},
            startLog};
}

std::expected<void, QString> DaemonLauncher::StartDetached(
    const Command& command) {
    auto owned = std::make_unique<QProcess>();
    QProcess& process = *owned;
    process.setProgram(command.Program);
    process.setArguments(command.Arguments);
    process.setWorkingDirectory(QDir::homePath());
    if (command.Environment) {
        process.setProcessEnvironment(*command.Environment);
    }
    process.setStandardInputFile(QProcess::nullDevice());
    if (!command.StartLog.isEmpty() &&
        QFileInfo(command.StartLog).dir().exists()) {
        process.setStandardOutputFile(command.StartLog, QIODevice::Append);
        process.setStandardErrorFile(command.StartLog, QIODevice::Append);
    } else {
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
    }
    QProcess::UnixProcessParameters parameters;
    parameters.flags = QProcess::UnixProcessFlag::CreateNewSession |
                       QProcess::UnixProcessFlag::CloseFileDescriptors |
                       QProcess::UnixProcessFlag::ResetSignalHandlers;
    process.setUnixProcessParameters(parameters);
    process.start();
    if (!process.waitForStarted()) {
        return std::unexpected(process.errorString());
    }
    // ~QProcess kills a running child, and roostd has to outlive the window:
    // the object is let go and deletes itself only after the child has ended.
    // The list keeps it reachable for the leak checker.
    static auto* const RUNNING = new QList<QProcess*>;
    QProcess* child = owned.release();
    RUNNING->append(child);
    QObject::connect(child, &QProcess::finished, child,
                     [child, exited = command.Exited, pid = child->processId()](
                         int code, QProcess::ExitStatus status) {
                         RUNNING->removeOne(child);
                         child->deleteLater();
                         if (exited) {
                             exited(status == QProcess::NormalExit ? code : -1,
                                    pid);
                         }
                     });
    return {};
}

DaemonLauncher::DaemonLauncher(
    api::Api& api, Command command, std::chrono::milliseconds startTimeout,
    StartFunction start, std::optional<LoginEnvironment::Settings> environment,
    std::chrono::milliseconds stopTimeout, QObject* parent)
    : QObject(parent),
      Command_(std::move(command)),
      Start_(std::move(start)),
      StopTimeout_(stopTimeout) {
    if (environment) {
        Login_ = std::make_unique<LoginEnvironment>(std::move(*environment));
        connect(Login_.get(), &LoginEnvironment::Finished, this, [this] {
            // Nobody has answered meanwhile (a connection ends the start).
            if (Starting_) {
                StartProcess();
            }
        });
    }
    StopPoll_.setInterval(STOP_POLL_MS);
    connect(&StopPoll_, &QTimer::timeout, this, &DaemonLauncher::PollStop);
    Timeout_.setSingleShot(true);
    Timeout_.setInterval(startTimeout);
    connect(&Timeout_, &QTimer::timeout, this, &DaemonLauncher::OnTimeout);
    connect(&api, &api::Api::NoListener, this, &DaemonLauncher::OnNoListener);
    const auto answered = [this] {
        GaveUp_ = false;
        SetFailure({});
        SetStarting(false);
    };
    connect(&api, &api::Api::Connected, this, answered);
    connect(&api, &api::Api::Refused, this, answered);
}

void DaemonLauncher::OnNoListener() {
    // A restart starts the new roostd itself, when the old one has gone.
    if (Starting_ || Restarting_ || GaveUp_) {
        return;
    }
    BeginStart();
}

bool DaemonLauncher::BeginStart() {
    if (Login_ != nullptr && !Login_->Ready()) {
        // The first start waits for the environment: Finished starts it (at
        // once, from here, if there is nothing to wait for). The timeout of
        // the start does not run before that (OnTimeout) and begins with it.
        SetStarting(true);
        Login_->Start();
        return true;
    }
    return StartProcess();
}

bool DaemonLauncher::StartProcess() {
    Command command = Command_;
    if (Login_ != nullptr) {
        command.Environment = Login_->Environment();
    }
    GaveUp_ = false;
    ExitReason_.clear();
    command.StartLog = StartLogPath();
    LogPath_ = command.StartLog;
    LogOffset_ = QFileInfo(LogPath_).size();
    command.Exited = [self = QPointer(this), start = ++StartNumber_](
                         int exitCode, qint64 pid) {
        if (self) {
            self->OnExited(start, exitCode, pid);
        }
    };
    if (const auto started = Start_(command); !started) {
        qWarning("roost: cannot start %s: %s; the window shows the failure",
                 qPrintable(Command_.Program), qPrintable(started.error()));
        SetFailure(
            QStringLiteral("Could not start roostd: %1").arg(started.error()));
        SetStarting(false);
        return false;
    }
    // A failure stays until roostd answers: the retries keep starting it, and
    // the banner keeps saying why the previous start failed.
    SetStarting(true);
    return true;
}

void DaemonLauncher::Restart(const QString& socketPath, qint64 peerPid) {
    if (Restarting_) {
        return;
    }
    SetFailure({});
    LockPath_ = socketPath + QStringLiteral(".lock");
    QLockFile lock(LockPath_);
    lock.setStaleLockTime(0);
    qint64 pid = 0;
    QString host;
    QString application;
    // The connection tells who answered it; the lock only has to agree. A pid
    // from the lock alone could be another roostd's, or a reused one.
    if (peerPid <= 1 || peerPid == QCoreApplication::applicationPid()) {
        FailRestart(QStringLiteral("the process that answered the window is "
                                   "not known (pid %1)")
                        .arg(peerPid));
        return;
    }
    if (!lock.getLockInfo(&pid, &host, &application)) {
        FailRestart(QStringLiteral("%1 names no process").arg(LockPath_));
        return;
    }
    // Only the process that refused is signalled, and only if the lock is
    // roostd's and names it. The host of the lock is not compared: a peer of
    // a local socket is on this host, and the host name changes with the
    // network.
    if (application != QLatin1String(protocol::DAEMON_APPLICATION_NAME)) {
        FailRestart(QStringLiteral("%1 is held by %2 (pid %3), not by roostd")
                        .arg(LockPath_, application, QString::number(pid)));
        return;
    }
    if (pid != peerPid) {
        FailRestart(QStringLiteral("%1 names pid %2, but the socket was "
                                   "answered by pid %3")
                        .arg(LockPath_)
                        .arg(pid)
                        .arg(peerPid));
        return;
    }
    // A lock that can be taken is a file left by a roostd that died, and its
    // pid may be anybody's by now.
    if (lock.tryLock(0)) {
        lock.unlock();
        FailRestart(QStringLiteral("%1 is not held by a running process")
                        .arg(LockPath_));
        return;
    }
    if (::kill(static_cast<pid_t>(pid), SIGTERM) != 0) {
        FailRestart(QStringLiteral("cannot signal pid %1: %2")
                        .arg(pid)
                        .arg(QString::fromLocal8Bit(std::strerror(errno))));
        return;
    }
    StopPid_ = pid;
    StopClock_.start();
    SetRestarting(true);
    StopPoll_.start();
}

void DaemonLauncher::PollStop() {
    QLockFile probe(LockPath_);
    probe.setStaleLockTime(0);
    if (probe.tryLock(0)) {
        // Released: the socket is closed. The probe lets go before the new
        // roostd takes the lock.
        probe.unlock();
        StopPoll_.stop();
        SetRestarting(false);
        // The start that follows is the user's restart, until it ends.
        FromRestart_ = true;
        if (BeginStart()) {
            emit Restarted();
        }
        return;
    }
    // The lock is held, but by another roostd than the one that was stopped
    // (the second window's restart, an auto-start): the old one is gone and
    // somebody else has started the new one. Nothing to start, nothing failed;
    // a refused window still has to connect to it (Restarted). The probe of
    // another window holds the lock for a moment too: that is not a roostd.
    qint64 holder = 0;
    QString host;
    QString application;
    if (probe.getLockInfo(&holder, &host, &application) && holder > 1 &&
        holder != StopPid_ &&
        application == QLatin1String(protocol::DAEMON_APPLICATION_NAME)) {
        StopPoll_.stop();
        SetRestarting(false);
        emit Restarted();
        return;
    }
    if (StopClock_.hasExpired(StopTimeout_.count())) {
        StopPoll_.stop();
        // The window may be connected (the Plugins page, which reconnects by
        // itself) or refused (the banner's Retry): no button is named here.
        FailRestart(
            QStringLiteral("roostd (pid %1) did not exit in %2 s; stop "
                           "it yourself")
                .arg(StopPid_)
                .arg(std::chrono::duration<double>(StopTimeout_).count(), 0,
                     'g', 3));
    }
}

void DaemonLauncher::FailRestart(const QString& reason) {
    SetFailure(QStringLiteral("Could not restart roostd: %1").arg(reason));
    SetRestarting(false);
}

void DaemonLauncher::SetRestarting(bool restarting) {
    if (std::exchange(Restarting_, restarting) != restarting) {
        emit RestartingChanged(restarting);
    }
}

void DaemonLauncher::OnTimeout() {
    if (Login_ != nullptr && !Login_->Ready()) {
        return;  // still reading the environment; the start has not begun
    }
    QString failure = QStringLiteral("roostd did not start");
    if (!ExitReason_.isEmpty()) {
        failure += QStringLiteral(": ") + ExitReason_;
    }
    if (QFileInfo::exists(LogPath_)) {
        failure += QStringLiteral("; see %1").arg(LogPath_);
    }
    if (failure != Failure_) {
        qWarning("roost: %s", qUtf8Printable(failure));
    }
    // Before the end of the start, so that the banner changes once.
    SetFailure(std::move(failure));
    SetStarting(false);
}

QString DaemonLauncher::StartLogPath() {
    const QString& wanted = Command_.StartLog;
    if (wanted.isEmpty() ||
        (InOwnDirectory(wanted) && OpensOwnFile(wanted, O_CREAT))) {
        return wanted;
    }
    // One file for all the starts of this window. mkstemp makes it anew, 0600.
    if (!OpensOwnFile(FallbackLog_, 0)) {
        QTemporaryFile file(QDir::tempPath() +
                            QStringLiteral("/roostd.start.XXXXXX.log"));
        file.setAutoRemove(false);
        FallbackLog_ = file.open() ? file.fileName() : QString();
    }
    return FallbackLog_;
}

void DaemonLauncher::OnExited(int start, int exitCode, qint64 pid) {
    // Not the start in flight: a roostd that served and ended later, or one
    // that was given up on. A clean exit says nothing.
    if (start != StartNumber_ || !Starting_ || exitCode == 0) {
        return;
    }
    ExitReason_ = StartLogReason(pid);
    if (exitCode != protocol::DAEMON_EXIT_REFUSED) {
        return;  // may pass: the timeout ends the start, the next one tries
    }
    GaveUp_ = true;
    QString failure = QStringLiteral("roostd did not start");
    if (!ExitReason_.isEmpty()) {
        failure += QStringLiteral(": ") + ExitReason_;
    } else if (QFileInfo::exists(LogPath_)) {
        failure += QStringLiteral(": see %1").arg(LogPath_);
    }
    failure += u'.';
    if (!ExitReason_.endsWith(QLatin1String(protocol::DAEMON_RESTART_ROOST))) {
        failure += QStringLiteral(" Then press Retry.");
    }
    qWarning("roost: %s", qUtf8Printable(failure));
    SetFailure(failure);
    SetStarting(false);
}

QString DaemonLauncher::StartLogReason(qint64 pid) const {
    QFile log(LogPath_);
    if (!log.open(QIODevice::ReadOnly) ||
        !log.seek(std::max(LogOffset_, log.size() - MAX_REASON_BYTES))) {
        return {};
    }
    // The line of core/log_sink.hpp; roostd starts its message with its name.
    static const QRegularExpression RECORD(QStringLiteral(
        "^\\S+ pid=(\\d+) ([DIWCF]) (?:[\\w.]+: )?(?:roostd: )?(.*)$"));
    QString last;
    QString reason;
    for (const QString& line :
         QString::fromUtf8(log.readAll()).split(u'\n', Qt::SkipEmptyParts)) {
        if (const auto match = RECORD.match(line); match.hasMatch()) {
            // Another window's roostd appends to the same file.
            if (match.captured(1).toLongLong() != pid) {
                continue;
            }
            if (match.captured(2) == u"C" || match.captured(2) == u"F") {
                reason = match.captured(3);
            }
        }
        last = line;
    }
    return (reason.isEmpty() ? last : reason).left(MAX_REASON_CHARS);
}

void DaemonLauncher::AllowStart() {
    if (std::exchange(GaveUp_, false)) {
        SetFailure({});
    }
}

void DaemonLauncher::SetStarting(bool starting) {
    if (starting) {
        Timeout_.start();
    } else {
        Timeout_.stop();
        FromRestart_ = false;
    }
    if (std::exchange(Starting_, starting) != starting) {
        emit StartingChanged(starting);
    }
}

void DaemonLauncher::ClearFailure() { SetFailure({}); }

void DaemonLauncher::SetFailure(QString failure) {
    if (Failure_ != failure) {
        Failure_ = std::move(failure);
        emit FailureChanged();
    }
}

}  // namespace roost
