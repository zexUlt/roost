#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QSocketNotifier>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>

#include "core/log_file.hpp"
#include "core/log_handler.hpp"
#include "core/log_sink.hpp"
#include "core/protocol.hpp"
#include "core/store.hpp"
#include "core/version.hpp"
#include "roostd/dump.hpp"
#include "roostd/keymap_service.hpp"
#include "roostd/log_counts_service.hpp"
#include "roostd/manifest.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"
#include "roostd/session_channels.hpp"
#include "roostd/store_service.hpp"
#include "roostd/terminal_colors_service.hpp"

namespace {

// The signal handler writes a byte here; the event loop reads it.
int STOP_PIPE[2] = {-1, -1};

void RequestStop(int /*signal*/) {
    const int savedErrno = errno;
    const char byte = 0;
    // The write end does not block: a full pipe already holds a stop request.
    [[maybe_unused]] const ssize_t written = ::write(STOP_PIPE[1], &byte, 1);
    errno = savedErrno;
}

// SIGTERM and SIGINT end the event loop, so the socket, its lock and the
// backends are cleaned up on the way out.
bool StopOnSignals(QCoreApplication& app) {
    if (::pipe(STOP_PIPE) != 0) {
        return false;
    }
    for (const int fd : STOP_PIPE) {
        // Child processes do not inherit it.
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
            return false;
        }
    }
    if (::fcntl(STOP_PIPE[1], F_SETFL, O_NONBLOCK) != 0) {
        return false;
    }
    struct sigaction action{};
    action.sa_handler = RequestStop;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (::sigaction(SIGTERM, &action, nullptr) != 0 ||
        ::sigaction(SIGINT, &action, nullptr) != 0) {
        return false;
    }
    auto* notifier =
        new QSocketNotifier(STOP_PIPE[0], QSocketNotifier::Read, &app);
    QObject::connect(notifier, &QSocketNotifier::activated, &app,
                     &QCoreApplication::quit);
    return true;
}

// Whether the arguments name --log, for the message pattern: it has to be set
// before the application object exists, and the parser runs after it.
bool NamesLogOption(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "--log" || argument.starts_with("--log=")) {
            return true;
        }
    }
    return false;
}

// roostd's fd 2 is its log file now: the records go to it in the format of the
// window's log, and nowhere else, so that no line comes twice. The sink and the
// handler stay until the process ends (core/log_handler.hpp), for the threads
// that may log while it exits.
void LogInTheWindowsFormat() {
    if (!roost::LogMessagePatternIsInstalled()) {
        std::fputs(
            "roostd: QT_MESSAGE_PATTERN was read before roostd set its "
            "pattern; the log lines follow it\n",
            stderr);
    }
    auto sink = roost::LogSink::Duplicate(STDERR_FILENO);
    if (!sink) {
        qWarning("roostd: log lines keep Qt's default handler: %s",
                 qUtf8Printable(sink.error()));
        return;
    }
    roost::InstallLogHandler(std::move(*sink), roost::LogPassOn::No);
}

}  // namespace

int main(int argc, char* argv[]) {
    const qint64 startedMs = QDateTime::currentMSecsSinceEpoch();
    roost::OpenClosedStdio();
    // Every record of roostd's own is counted from here on, with or without
    // --log (logs.counts): the records go where they went, until --log
    // replaces this with the handler that writes the log file.
    roost::InstallLogCounting();
    // Before anything that can log: Qt reads the pattern at its first message.
    if (NamesLogOption(argc, argv)) {
        roost::InstallLogMessagePattern();
    }
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("roostd"));
    QCoreApplication::setApplicationVersion(
        QString::fromStdString(roost::VersionString()));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("roost daemon: agent sessions, PTYs, plugin backends"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption dump(
        QStringLiteral("dump"),
        QStringLiteral("Connect to the running roostd and print every frame "
                       "it sends: answers and all events."));
    parser.addOption(dump);
    const QCommandLineOption log(
        QStringLiteral("log"),
        QStringLiteral("Write stdout and stderr to <file>, with the stderr "
                       "of backends as records of roost.plugin.<id>, keeping "
                       "the previous one as <file>.1. Opened once roostd "
                       "holds the socket lock."),
        QStringLiteral("file"));
    parser.addOption(log);
    parser.process(app);

    if (parser.isSet(dump)) {
        return roost::Dump(roost::protocol::SocketPath());
    }

    const auto config = roost::ConfigDirectory();
    if (!config) {
        qCritical("roostd: %s", qUtf8Printable(config.error()));
        return 1;
    }
    if (!StopOnSignals(app)) {
        qCritical("roostd: cannot handle signals: %s", strerror(errno));
        return 1;
    }

    roost::Server server;
    const QString socketPath = roost::protocol::SocketPath();
    if (auto listening = server.Listen(socketPath); !listening) {
        qCritical("roostd: %s", qUtf8Printable(listening.error()));
        return 1;
    }
    // Only now: a roostd that lost the lock leaves the log of the winner alone.
    if (parser.isSet(log)) {
        if (auto redirected = roost::RedirectToLog(parser.value(log));
            !redirected) {
            qCritical("roostd: %s", qUtf8Printable(redirected.error()));
            return 1;
        }
        LogInTheWindowsFormat();
    }
    qInfo("roostd: listening on %s", qUtf8Printable(socketPath));

    // Gone before the server.
    roost::PluginHost plugins(server);
    // Read once: a plugin that is switched off or on in the settings is
    // loaded or left out at the next start.
    const QString bundled =
        roost::BundledPluginsDirectory(QCoreApplication::applicationDirPath());
    // Built-in is the built-in path, never the user's directory, even if
    // ROOST_PLUGINS_PATH names it.
    QStringList builtIn = roost::BuiltInPluginsPath(bundled);
    builtIn.removeAll(QDir::cleanPath(*config + QStringLiteral("/plugins")));
    plugins.Load(roost::PluginSearchPath(*config, bundled),
                 roost::ReadDisabledPlugins(roost::Store(*config)), builtIn);
    for (const QString& problem : plugins.Registry().Problems()) {
        qWarning("roostd: %s", qUtf8Printable(problem));
    }
    qInfo("roostd: %zu plugins loaded", plugins.Registry().Plugins().size());

    // Gone before the plugins, like the channels.
    roost::StoreService store(roost::Store(*config), server, plugins);

    // Gone before the plugins, whose registry it reads.
    roost::KeymapService keymap(*config, server, plugins.Registry());

    // Gone before the server, whose method it registers.
    roost::LogCountsService logCounts(server, roost::InstalledLogCounts(),
                                      startedMs);

    // Gone before the plugins.
    roost::SessionChannels sessions(server, plugins);

    // Gone before the channels, whose pool it sets the colors of.
    roost::TerminalColorsService terminalColors(roost::Store(*config), server,
                                                sessions.Pool());

    return QCoreApplication::exec();
}
