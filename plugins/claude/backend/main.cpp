// claude-adapter: the backend of the claude plugin (design.md §7). Speaks
// JSON-RPC 2.0 with roostd over stdio, one compact message per line, and
// exits when its stdin closes.

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkProxyFactory>
#include <QStandardPaths>

#include <chrono>
#include <csignal>

#include "claude/backend/adapter.hpp"
#include "claude/backend/status_line.hpp"
#include "common/backend_process.hpp"

int main(int argc, char** argv) {
    // A write to a closed stdout fails instead of killing the process.
    std::signal(SIGPIPE, SIG_IGN);
    roost::plugin::InstallStderrLogPattern();
    QCoreApplication app(argc, argv);

    roost::claude::AdapterOptions options;
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Lists Claude Code background sessions for roostd.");
    const QCommandLineOption pollMs(
        "poll-ms", "Milliseconds between runs of claude agents.", "ms");
    const QCommandLineOption timeoutMs(
        "timeout-ms", "Milliseconds a run of claude agents may take.", "ms");
    const QCommandLineOption commandTimeoutMs(
        "command-timeout-ms",
        "Milliseconds any command (stop, rm, respawn, --bg) may take.", "ms");
    const QCommandLineOption newSessionTimeoutMs(
        "new-session-timeout-ms",
        "Milliseconds claude --bg may take; overrides --command-timeout-ms.",
        "ms");
    const QCommandLineOption jobsDir(
        "jobs-dir",
        "Where Claude Code keeps <id>/state.json (default ~/.claude/jobs).",
        "dir");
    const QCommandLineOption acpStallMs(
        "acp-stall-ms",
        "Milliseconds the download of the chat adapter may get no new byte.",
        "ms");
    const QCommandLineOption acpLockPollMs(
        "acp-lock-poll-ms",
        "Milliseconds between tries of the lock of the chat adapter install.",
        "ms");
    const QCommandLineOption acpTimeoutMs(
        "acp-timeout-ms",
        "Milliseconds the chat adapter may take to answer initialize or one "
        "_session/read.",
        "ms");
    const QCommandLineOption interruptGapMs(
        "interrupt-gap-ms",
        "Milliseconds in which a second interrupt of a chat sends no Esc.",
        "ms");
    const QCommandLineOption warmChatMs(
        "warm-chat-ms",
        "Milliseconds a closed chat stays loaded, with the adapter.", "ms");
    const QCommandLineOption maxWarmChats(
        "max-warm-chats", "How many closed chats stay loaded.", "n");
    const QCommandLineOption pasteSettleMs(
        "paste-settle-ms",
        "Milliseconds between the last pasted picture and the text of a send.",
        "ms");
    const QCommandLineOption arrivalSettleMs(
        "arrival-settle-ms",
        "Milliseconds before the second look for the record of a send.", "ms");
    const QCommandLineOption switchLimitMs(
        "switch-limit-ms",
        "Milliseconds a change of the model or effort waits for its answer.",
        "ms");
    const QCommandLineOption statusLineTimeoutMs(
        "status-line-timeout-ms",
        "Milliseconds a run of the status line command may take before it is "
        "killed.",
        "ms");
    const QCommandLineOption acpLockWaitMs(
        "acp-lock-wait-ms",
        "Milliseconds to wait for the lock of the chat adapter install that "
        "another process holds.",
        "ms");
    const QCommandLineOption acpTar(
        "acp-tar", "The tar that extracts the chat adapter (for tests).",
        "path");
    const QCommandLineOption imagesDir(
        "images-dir",
        "Where the pictures of the chat are kept (default <data dir>/"
        "claude-chat-images).",
        "dir");
    const QCommandLineOption dialogHook(
        "dialog-hook", "The helper of the PermissionRequest hook.", "path");
    const QCommandLineOption appImage(
        "appimage", "The AppImage that runs the helper (default $APPIMAGE).",
        "path");
    const QCommandLineOption marketplace(
        "marketplace", "The marketplace of the roost plugin of Claude Code.",
        "dir");
    const QCommandLineOption quotaPollMs(
        "quota-poll-ms",
        "Milliseconds between reads of the rate limits of the account (the "
        "first one is at once).",
        "ms");
    const QCommandLineOption quotaBackoffMaxMs(
        "quota-backoff-max-ms",
        "Milliseconds the wait after failed reads of the limits grows up to.",
        "ms");
    const QCommandLineOption quotaRequestTimeoutMs(
        "quota-request-timeout-ms",
        "Milliseconds a request of the limits may take.", "ms");
    const QCommandLineOption quotaLingerMs(
        "quota-linger-ms",
        "Milliseconds the adapter of the limits stays after the last open chat "
        "closed.",
        "ms");
    const QCommandLineOption quotaClockFile(
        "quota-clock-file",
        "For tests: a file with the Unix second that is now for the limits.",
        "path");
    parser.addOptions({quotaRequestTimeoutMs,
                       quotaClockFile,
                       quotaPollMs,
                       quotaBackoffMaxMs,
                       quotaLingerMs,
                       dialogHook,
                       appImage,
                       marketplace,
                       imagesDir,
                       pollMs,
                       timeoutMs,
                       commandTimeoutMs,
                       newSessionTimeoutMs,
                       jobsDir,
                       acpStallMs,
                       acpLockPollMs,
                       acpLockWaitMs,
                       acpTar,
                       acpTimeoutMs,
                       interruptGapMs,
                       pasteSettleMs,
                       arrivalSettleMs,
                       switchLimitMs,
                       statusLineTimeoutMs,
                       warmChatMs,
                       maxWarmChats});
    parser.addHelpOption();
    parser.process(app);
    // The flag, then the variable (tests that start roostd have no flag to
    // give), then the directory of Claude Code.
    options.JobsDir = parser.isSet(jobsDir) ? parser.value(jobsDir)
                      : qEnvironmentVariableIsSet("ROOST_CLAUDE_JOBS_DIR")
                          ? qEnvironmentVariable("ROOST_CLAUDE_JOBS_DIR")
                          : (qEnvironmentVariable("CLAUDE_CONFIG_DIR").isEmpty()
                                 ? QDir::homePath() + "/.claude"
                                 : qEnvironmentVariable("CLAUDE_CONFIG_DIR")) +
                                "/jobs";
    options.PollInterval =
        roost::plugin::Milliseconds(parser.value(pollMs), options.PollInterval);
    options.PollTimeout = roost::plugin::Milliseconds(parser.value(timeoutMs),
                                                      options.PollTimeout);
    // One value for every command: the defaults differ per command, a test
    // wants a short one for all.
    if (const std::chrono::milliseconds all = roost::plugin::Milliseconds(
            parser.value(commandTimeoutMs), std::chrono::milliseconds::zero());
        all > std::chrono::milliseconds::zero()) {
        options.Timeouts = {all, all, all, all, all};
    }
    options.Timeouts.NewSession = roost::plugin::Milliseconds(
        parser.value(newSessionTimeoutMs), options.Timeouts.NewSession);

    // The chat adapter: downloaded into the data directory of roost
    // (design.md §8), ROOST_DATA first. The pinned record is in the directory
    // of the plugin, where roostd starts the backend (on macOS the binary
    // itself is elsewhere); ROOST_CLAUDE_ACP_PIN is another one, for tests.
    options.Chat.DataDir =
        qEnvironmentVariableIsSet("ROOST_DATA")
            ? qEnvironmentVariable("ROOST_DATA")
        : QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                .isEmpty()
            ? QString()
            : QStandardPaths::writableLocation(
                  QStandardPaths::GenericDataLocation) +
                  QStringLiteral("/roost");
    if (!options.Chat.DataDir.isEmpty()) {
        options.Reading.ImagesDir =
            options.Chat.DataDir + QStringLiteral("/claude-chat-images");
        options.Reading.TurnLimitsPath =
            options.Chat.DataDir +
            QStringLiteral("/claude-limits/status-input.json");
    }
    if (parser.isSet(imagesDir)) {
        options.Reading.ImagesDir = parser.value(imagesDir);
    }
    options.Chat.PinPath =
        qEnvironmentVariableIsSet("ROOST_CLAUDE_ACP_PIN")
            ? qEnvironmentVariable("ROOST_CLAUDE_ACP_PIN")
            : QDir::currentPath() + QStringLiteral("/backend/claude-acp.json");
    // The record of a test may point at a local http server; the shipped one
    // is https only.
    options.Chat.AllowHttp = qEnvironmentVariableIsSet("ROOST_CLAUDE_ACP_PIN");
    options.Chat.LockWait = roost::plugin::Milliseconds(
        parser.value(acpLockWaitMs), options.Chat.LockWait);
    if (parser.isSet(acpTar)) {
        options.Chat.TarProgram = parser.value(acpTar);
    }
    options.Chat.StallTimeout = roost::plugin::Milliseconds(
        parser.value(acpStallMs), options.Chat.StallTimeout);
    options.Chat.LockPoll = roost::plugin::Milliseconds(
        parser.value(acpLockPollMs), options.Chat.LockPoll);
    options.Reading.Reader.Timeout = roost::plugin::Milliseconds(
        parser.value(acpTimeoutMs), options.Reading.Reader.Timeout);
    options.Reading.PasteSettle = roost::plugin::Milliseconds(
        parser.value(pasteSettleMs), options.Reading.PasteSettle);
    options.Reading.ArrivalSettle = roost::plugin::Milliseconds(
        parser.value(arrivalSettleMs), options.Reading.ArrivalSettle);
    options.Reading.SwitchLimit = roost::plugin::Milliseconds(
        parser.value(switchLimitMs), options.Reading.SwitchLimit);
    options.Reading.WarmFor = roost::plugin::Milliseconds(
        parser.value(warmChatMs), options.Reading.WarmFor);
    if (parser.isSet(maxWarmChats)) {
        bool ok = false;
        const int count = parser.value(maxWarmChats).toInt(&ok);
        if (ok && count >= 0) {
            options.Reading.MaxWarmChats = static_cast<std::size_t>(count);
        }
    }
    options.Reading.StatusLineTimeout = roost::plugin::Milliseconds(
        parser.value(statusLineTimeoutMs), options.Reading.StatusLineTimeout);
    // The managed settings of an organisation: the system path, or the one of
    // the variable (tests give a file of their own, none is read from the
    // real system directory).
    options.Reading.ManagedSettings =
        qEnvironmentVariableIsSet("ROOST_CLAUDE_MANAGED_SETTINGS")
            ? qEnvironmentVariable("ROOST_CLAUDE_MANAGED_SETTINGS")
            : roost::claude::DefaultManagedSettingsPath();
    options.Reading.ClaudeProgram = options.Program;
    options.Reading.QuotaPoll = roost::plugin::Milliseconds(
        parser.value(quotaPollMs), options.Reading.QuotaPoll);
    options.Reading.QuotaBackoffMax = roost::plugin::Milliseconds(
        parser.value(quotaBackoffMaxMs), options.Reading.QuotaBackoffMax);
    options.Reading.QuotaRequestTimeout =
        roost::plugin::Milliseconds(parser.value(quotaRequestTimeoutMs),
                                    options.Reading.QuotaRequestTimeout);
    options.Reading.QuotaLinger = roost::plugin::Milliseconds(
        parser.value(quotaLingerMs), options.Reading.QuotaLinger);
    if (parser.isSet(quotaClockFile)) {
        // A file that is not there for a moment (it is replaced) keeps the
        // last second read.
        options.Reading.Clock = [path = parser.value(quotaClockFile),
                                 last = qint64{0}]() mutable {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                bool ok = false;
                const qint64 seconds = file.readAll().trimmed().toLongLong(&ok);
                if (ok) {
                    last = seconds;
                }
            }
            return last;
        };
    }
    options.Reading.InterruptGap = roost::plugin::Milliseconds(
        parser.value(interruptGapMs), options.Reading.InterruptGap);
    // The helper is a binary of the application, beside roostd and the
    // adapter on macOS, in bin/ on Linux (design.md §8); the marketplace is
    // in the directory of the plugin, where roostd starts the backend.
    options.DialogHook = parser.value(dialogHook);
    const QString here =
        QFileInfo(QCoreApplication::applicationFilePath()).canonicalPath();
    if (!parser.isSet(dialogHook)) {
        for (const QString& candidate :
             {here + QStringLiteral("/roost-claude-hook"),
              here + QStringLiteral("/../../../../../bin/roost-claude-hook")}) {
            if (QFileInfo::exists(candidate)) {
                options.DialogHook = QDir::cleanPath(candidate);
                break;
            }
        }
    }
    // An $APPIMAGE of another app's environment does not count: this backend
    // has to run inside $APPDIR (as DaemonLauncher::CommandFor checks; the
    // plugin does not link roost_core for five lines).
    const QString appDir = QDir::cleanPath(qEnvironmentVariable("APPDIR"));
    const bool inAppImage =
        !qEnvironmentVariable("APPDIR").isEmpty() &&
        (here == appDir || here.startsWith(appDir + QLatin1Char('/')));
    options.AppImage = parser.isSet(appImage) ? parser.value(appImage)
                       : inAppImage           ? qEnvironmentVariable("APPIMAGE")
                                              : QString();
    options.Marketplace =
        parser.isSet(marketplace)
            ? parser.value(marketplace)
            : QDir::currentPath() + QStringLiteral("/claude-marketplace");
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    roost::claude::Adapter adapter(options, roost::plugin::SendStdio);

    return roost::plugin::RunStdio(
        app, [&adapter](QByteArrayView line) { return adapter.Handle(line); },
        [&adapter] { adapter.Start(); });
}
