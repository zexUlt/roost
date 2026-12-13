// `roost --smoke-sessions` as a process, the way a package check runs it: the
// real roostd with the built-in plugins behind a fake `claude`, in a temporary
// ROOST_CONFIG/ROOST_SOCKET/ROOST_PLUGINS_PATH. It exits 0 when the sessions
// are listed in the window; it exits 1 with the reason when the sessions
// plugin has lost its QML module (RoostSessions), and when claude lists no
// sessions (after the timeout of the mode, so that case takes as long). When
// the store marks a session as opened, the window attaches to it at start and
// the mode exits 0 only once the attach has started; it exits 1 with the
// reason when roostd refuses to open that session.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include <csignal>
#include <memory>

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 10000;
// The SDK of this build as the manifest writes it (roost/plugin.h).
const QString SDK_VERSION = QStringLiteral("%1.%2")
                                .arg(ROOST_SDK_VERSION_MAJOR)
                                .arg(ROOST_SDK_VERSION_MINOR);
// The Qt the manifest of the notifications case names instead of this build's.
const QString OTHER_QT = QStringLiteral("6.0");
// The mode gives up after 20 s (src/roost/main.cpp); and the window starts.
constexpr int NOT_READY_WAIT_MS = 60000;

// The session the store marks as opened (a session of claude_agents.json), and
// the one of the fixture agent, which cannot be attached to.
constexpr const char* OPENED = "claude/bg-0a1b2c3d";
constexpr const char* UNATTACHABLE = "fx-agent/s1";

// A fake `claude`: `agents` prints the agents.json next to it, `attach <id>`
// writes its pid to attach.pid (the file is there whole or not at all) and
// stays until it is killed.
constexpr const char* FAKE_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents) cat "$dir/agents.json" ;;
attach) echo $$ > "$dir/attach.pid.new" && mv "$dir/attach.pid.new" "$dir/attach.pid"; exec sleep 60 ;;
*) exit 2 ;;
esac
)sh";

bool WriteFile(const QString& path, const QByteArray& content,
               QFile::Permissions permissions = {}) {
    QFile file(path);
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) ||
        !file.open(QIODevice::WriteOnly) ||
        file.write(content) != content.size()) {
        return false;
    }
    return permissions == QFile::Permissions{} ||
           file.setPermissions(permissions);
}

QByteArray ReadFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

}  // namespace

class SmokeSessionsTest : public QObject {
    Q_OBJECT

private:
    // The fake claude with the given `claude agents --json` output.
    bool WriteClaude(const QByteArray& agents) const {
        const QString bin = Bin_.path();
        return WriteFile(
                   bin + "/claude", FAKE_CLAUDE,
                   QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) &&
               WriteFile(bin + "/agents.json", agents);
    }

    // The built-in plugins in the plugin directory of the daemon, by link.
    // `notifications` carries a native library (roost_add_plugin): the window
    // opens it before the plugin's QML, so a library that cannot be loaded
    // fails every run of this test.
    // The plugin `broken` is a copy of plugin.json and the panel of the plugin
    // without something it needs: `sessions` without its QML module, `terminal`
    // with a QML file that does not parse. `badManifest` adds a directory
    // whose plugin.json is not JSON, which roostd reports as a problem.
    // `refusedNative` adds a plugin whose native library the window refuses
    // (built with another minor of the SDK than its manifest says).
    enum class EFault {
        None,
        SessionsWithoutModule,
        BrokenTerminal,
        BadManifest,
        RefusedNative,
        NotificationsQtMismatch
    };

    bool LinkPlugins(EFault fault) const {
        const QString plugins = Daemon_->PluginsPath();
        if (!QDir().mkpath(plugins)) {
            return false;
        }
        const QString source = QStringLiteral(ROOST_PLUGINS_DIR);
        const QString copied =
            fault == EFault::SessionsWithoutModule ? QStringLiteral("sessions")
            : fault == EFault::BrokenTerminal      ? QStringLiteral("terminal")
                                                   : QString();
        for (const QString& id :
             {QStringLiteral("claude"), QStringLiteral("notifications"),
              QStringLiteral("terminal"), QStringLiteral("sessions")}) {
            if (id == QLatin1String("notifications") &&
                fault == EFault::NotificationsQtMismatch) {
                continue;
            }
            if (id != copied &&
                !QFile::link(source + "/" + id, plugins + "/" + id)) {
                return false;
            }
        }
        if (fault == EFault::NotificationsQtMismatch) {
            return LinkNotificationsWithOtherQt(plugins, source);
        }
        if (fault == EFault::BadManifest) {
            return WriteFile(plugins + "/garbled/plugin.json", "{ not json");
        }
        if (fault == EFault::RefusedNative) {
            // roostd accepts the manifest (the SDK it names is this one); the
            // library says it is built with the next minor.
            const QString suffix =
#ifdef Q_OS_MACOS
                QStringLiteral(".dylib");
#else
                QStringLiteral(".so");
#endif
            return Daemon_->AddQmlPlugin(
                       "other_minor", {}, {}, "1.0.0",
                       QJsonObject{{"library", "lib/libother_minor"},
                                   {"sdk", SDK_VERSION}}) &&
                   Daemon_->AddNativeLibrary(
                       "other_minor",
                       QStringLiteral(SDK_HOST_FIXTURES_DIR "/other_minor/lib/"
                                                            "libother_minor") +
                           suffix);
        }
        if (copied.isEmpty()) {
            return true;
        }
        const QString from = source + "/" + copied;
        const QString panel = copied == QLatin1String("sessions")
                                  ? QStringLiteral("SessionsPanel.qml")
                                  : QStringLiteral("TerminalPanel.qml");
        return WriteFile(plugins + "/" + copied + "/plugin.json",
                         ReadFile(from + "/plugin.json")) &&
               WriteFile(plugins + "/" + copied + "/qml/" + panel,
                         fault == EFault::BrokenTerminal
                             ? QByteArray("import QtQuick\nItem { ][ }\n")
                             : ReadFile(from + "/qml/" + panel));
    }

    // The real notifications plugin (its files by link) with a manifest that
    // says native.qt is 6.0: roostd accepts it (the same major, a lower
    // minor), the window opens the real library, which says the Qt it is built
    // with, and refuses it. Only a library that was opened and queried can
    // be refused for that.
    bool LinkNotificationsWithOtherQt(const QString& plugins,
                                      const QString& source) const {
        const QString from = source + "/notifications";
        const QString to = plugins + "/notifications";
        QJsonObject manifest =
            QJsonDocument::fromJson(ReadFile(from + "/plugin.json")).object();
        QJsonObject native = manifest.value("native").toObject();
        native.insert("qt", OTHER_QT);
        manifest.insert("native", native);
        if (!WriteFile(to + "/plugin.json", QJsonDocument(manifest).toJson(
                                                QJsonDocument::Compact))) {
            return false;
        }
        for (const QString& entry : {"lib", "backend", "qml"}) {
            if (!QFile::link(from + "/" + entry, to + "/" + entry)) {
                return false;
            }
        }
        return true;
    }

    // roostd with the plugins and the fake claude; false if any step failed.
    // `opened` is the session the store marks as opened, so that the window
    // attaches to it at start; with `fixtureAgent` roostd also lists the
    // session of an agent that cannot be attached to.
    bool Prepare(EFault fault, const QByteArray& agents,
                 const QString& opened = {}, bool fixtureAgent = false) {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        if (!Bin_.isValid() || !Daemon_->IsValid() || !WriteClaude(agents) ||
            !LinkPlugins(fault)) {
            return false;
        }
        if (fixtureAgent && !Daemon_->AddFixturePlugin(
                                "fx", QStringLiteral(FIXTURE_BACKEND_PATH))) {
            return false;
        }
        // The store document of the sessions plugin (design.md §8).
        if (!opened.isEmpty() &&
            !WriteFile(Daemon_->ConfigPath() + "/sessions.json",
                       QByteArray("{\"version\":1,\"view\":{\"opened\":\"") +
                           opened.toUtf8() + "\"}}")) {
            return false;
        }
        return StartDaemon();
    }

    QString AttachPidFile() const { return Bin_.filePath("attach.pid"); }

    // Whether roostd has a child that is the attach of the fake claude: the
    // script (`claude attach <id>`) or the `sleep` it turns into. roostd's
    // answer to session.open comes after the exec of the program, so from then
    // on the child is there, whatever the script has done by now; unlike
    // attach.pid, which the script writes some forks later, as slowly as the
    // machine is loaded.
    bool DaemonHasAttachChild() const {
        QProcess ps;
        ps.start("ps", {"-A", "-o", "ppid=,args="});
        if (!ps.waitForFinished(TIMEOUT_MS) ||
            ps.exitStatus() != QProcess::NormalExit) {
            return false;
        }
        const QString parent =
            QString::number(Daemon_->ProcessId()) + QLatin1Char(' ');
        const QString attach = QStringLiteral("claude attach ");
        const QString sleep = QStringLiteral("sleep 60");
        for (const QString& raw :
             QString::fromUtf8(ps.readAllStandardOutput()).split('\n')) {
            const QString line = raw.trimmed();
            if (!line.startsWith(parent)) {
                continue;
            }
            const QString args = line.sliced(parent.size()).trimmed();
            if (args.contains(attach) || args == sleep) {
                return true;
            }
        }
        return false;
    }

    bool StartDaemon() {
        // The daemon inherits the environment of this process.
        Path_ = std::make_unique<testing::ScopedEnv>(
            "PATH", Bin_.path().toUtf8() + ':' + qgetenv("PATH"));
        return Daemon_->Start(QStringLiteral(ROOSTD_PATH));
    }

    // Runs `roost --smoke-sessions` against the daemon to its end.
    void RunWindow(int waitMs, QElapsedTimer& elapsed) {
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert("QT_QPA_PLATFORM", "offscreen");
        environment.insert("QML_DISABLE_DISK_CACHE", "1");
        environment.insert("ROOST_SOCKET", Daemon_->SocketPath());
        environment.insert("ROOST_CONFIG", Daemon_->ConfigPath());
        Window_.setProcessEnvironment(environment);
        elapsed.start();
        // --no-spawn: the daemon of the case is up, and a window that lost it
        // must fail the case, not start a detached roostd that outlives it.
        Window_.start(ROOST_PATH, {"--no-spawn", "--smoke-sessions"});
        if (!Window_.waitForFinished(waitMs)) {
            Window_.kill();
            Window_.waitForFinished(TIMEOUT_MS);
            QFAIL("roost --smoke-sessions did not end");
        }
        QCOMPARE(Window_.exitStatus(), QProcess::NormalExit);
        Errors_ = QString::fromUtf8(Window_.readAllStandardError());
    }

    QTemporaryDir Bin_;
    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Path_;
    QProcess Window_;
    QString Errors_;

private slots:
    void cleanup() {
        if (Window_.state() != QProcess::NotRunning) {
            Window_.kill();
            Window_.waitForFinished(TIMEOUT_MS);
        }
        // The daemon first: it uses the PATH that Path_ restores.
        Daemon_.reset();
        Path_.reset();
        // The fake attach, if roostd left it behind.
        if (const qint64 pid = ReadFile(AttachPidFile()).trimmed().toLongLong();
            pid > 1) {
            ::kill(static_cast<pid_t>(pid), SIGKILL);
        }
        // Bin_ lives as long as the test object: the next case starts clean.
        QFile::remove(AttachPidFile());
    }

    void ExitsZeroWhenTheSessionsAreListed() {
        QVERIFY(Prepare(
            EFault::None,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QVERIFY2(Window_.exitCode() == 0, qPrintable(Errors_));
        qInfo("ready in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // The window opens the session the store marks as opened, and the mode
    // does not end before roostd has started the attach to it: the attach
    // process of roostd is there as soon as the window has exited. It is looked
    // for once, not waited for: a window that exits with the open sent but not
    // answered still gets its attach started a moment later, and waiting would
    // hide that. What the process does after it started (attach.pid) is not the
    // promise of the mode, and not looked at before the process is seen.
    void WaitsForTheAttachOfTheOpenedSession() {
        QVERIFY(Prepare(
            EFault::None,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")),
            OPENED));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QVERIFY2(Window_.exitCode() == 0, qPrintable(Errors_));
        QVERIFY2(DaemonHasAttachChild(), "the attach had not started");
        qInfo("ready in %lld ms", static_cast<long long>(elapsed.elapsed()));
        // For cleanup(): the script has written its pid by now, or soon.
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(AttachPidFile()), TIMEOUT_MS);
    }

    // No session is opened at start: nothing is waited for and nothing is
    // attached.
    void WaitsForNoAttachWhenNoSessionIsOpened() {
        QVERIFY(Prepare(
            EFault::None,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QVERIFY2(Window_.exitCode() == 0, qPrintable(Errors_));
        QVERIFY(!QFile::exists(AttachPidFile()));
    }

    // roostd refuses to open the session of the store: the mode fails at once
    // with the reason, not after its timeout.
    void FailsWhenTheOpenedSessionCannotBeOpened() {
        QVERIFY(Prepare(
            EFault::None,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")),
            UNATTACHABLE, true));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QVERIFY2(Window_.exitCode() == 1, qPrintable(Errors_));
        QVERIFY2(Errors_.contains("roost --smoke-sessions: panel terminal.view "
                                  "could not open fx-agent/s1: "),
                 qPrintable(Errors_));
        // Well under SMOKE_SESSIONS_TIMEOUT (20 s), with room for a loaded
        // machine.
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // A package that lacks the QML module of the sessions plugin: --smoke
    // passes such a window, --smoke-sessions must not.
    void FailsWhenTheSessionsQmlModuleIsMissing() {
        QVERIFY(Prepare(
            EFault::SessionsWithoutModule,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(Errors_.contains("roost --smoke-sessions: panel sessions.list "
                                  "of plugin sessions is ignored: ") &&
                     Errors_.contains("RoostSessions"),
                 qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // The terminal panel does not load: the reason names terminal.view.
    void FailsWhenTheTerminalPanelDoesNotLoad() {
        QVERIFY(Prepare(
            EFault::BrokenTerminal,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(Errors_.contains("roost --smoke-sessions: panel terminal.view "
                                  "of plugin terminal is ignored: "),
                 qPrintable(Errors_));
        // Well under SMOKE_SESSIONS_TIMEOUT (20 s), with room for a loaded
        // machine.
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // A plugin roostd could not read: its problem is the reason.
    void FailsWhenRoostdReportsAPluginProblem() {
        QVERIFY(Prepare(
            EFault::BadManifest,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(Errors_.contains("roost --smoke-sessions: roostd: ") &&
                     Errors_.contains("garbled"),
                 qPrintable(Errors_));
        // Well under SMOKE_SESSIONS_TIMEOUT (20 s), with room for a loaded
        // machine.
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // The native library of a plugin is refused: its problem is the reason, as
    // for a QML panel that does not load.
    void FailsWhenANativeLibraryIsRefused() {
        QVERIFY(Prepare(
            EFault::RefusedNative,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(
            Errors_.contains("roost --smoke-sessions: plugin other_minor") &&
                Errors_.contains("the library is built with SDK"),
            qPrintable(Errors_));
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }

    // The library of notifications is really loaded by the window: with the
    // manifest naming another Qt the window refuses that library, and the
    // reason holds the Qt the library says it is built with. The plain case
    // above only shows that nothing went wrong.
    void LoadsTheNotificationsLibrary() {
        QVERIFY(Prepare(
            EFault::NotificationsQtMismatch,
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json"))));
        QElapsedTimer elapsed;
        RunWindow(TIMEOUT_MS * 3, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(
            Errors_.contains("roost --smoke-sessions: plugin notifications") &&
                Errors_.contains(QStringLiteral("the library links Qt %1.%2, "
                                                "the manifest says native.qt "
                                                "\"%3\"")
                                     .arg(QT_VERSION_MAJOR)
                                     .arg(QT_VERSION_MINOR)
                                     .arg(OTHER_QT)),
            qPrintable(Errors_));
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
    }

    // Both check modes at once is a mistake of the caller; no daemon needed.
    void RejectsSmokeTogetherWithSmokeSessions() {
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert("QT_QPA_PLATFORM", "offscreen");
        // The window's own log goes next to the socket: not to the real one.
        const QTemporaryDir logDir;
        QVERIFY(logDir.isValid());
        environment.insert("ROOST_SOCKET", logDir.filePath("roostd.sock"));
        Window_.setProcessEnvironment(environment);
        QElapsedTimer elapsed;
        elapsed.start();
        Window_.start(ROOST_PATH, {"--smoke", "--smoke-sessions"});
        QVERIFY(Window_.waitForFinished(TIMEOUT_MS));
        QCOMPARE(Window_.exitStatus(), QProcess::NormalExit);
        Errors_ = QString::fromUtf8(Window_.readAllStandardError());
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(Errors_.contains("--smoke does not go with --smoke-sessions"),
                 qPrintable(Errors_));
        // The start of a sanitizer build alone can take seconds.
        QVERIFY2(elapsed.elapsed() < 10000, qPrintable(Errors_));
    }

    void FailsAfterTheTimeoutWhenThereAreNoSessions() {
        QVERIFY(Prepare(EFault::None, "[]"));
        QElapsedTimer elapsed;
        RunWindow(NOT_READY_WAIT_MS, elapsed);
        QCOMPARE(Window_.exitCode(), 1);
        QVERIFY2(Errors_.contains("not ready within 20 s") &&
                     Errors_.contains("roostd lists no sessions"),
                 qPrintable(Errors_));
        qInfo("failed in %lld ms", static_cast<long long>(elapsed.elapsed()));
    }
};

QTEST_MAIN(SmokeSessionsTest)
#include "smoke_sessions_test.moc"
