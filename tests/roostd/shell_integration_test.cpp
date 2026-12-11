// Shell integration (design.md §3): which shells get the scripts and how, the
// setting that turns it on, and, with real zsh, bash and fish (a shell that is
// not installed is skipped), that a shell reports its directory (OSC 7) and its
// prompt marks (OSC 133) while the user's own files run as they do without it.

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "core/rpc_client.hpp"
#include "core/store.hpp"
#include "core/vt_terminal.hpp"
#include "roostd/backend.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"
#include "roostd/session_channels.hpp"
#include "roostd/shell_integration.hpp"
#include "roostd/terminal_colors_service.hpp"
#include "roostd/warm_pool.hpp"

namespace roost {

namespace {

constexpr int TIMEOUT_MS = 15000;

const QString DIR = QStringLiteral("/scripts");

QProcessEnvironment Environment(
    const QList<std::pair<QString, QString>>& variables = {}) {
    QProcessEnvironment environment;
    for (const auto& [name, value] : variables) {
        environment.insert(name, value);
    }
    return environment;
}

// A window of the daemon: the terminal of one shell channel, and every byte
// the shell wrote since the channel opened.
class Window {
public:
    Window() {
        QObject::connect(
            &Rpc, &RpcClient::SnapshotReceived, &Rpc,
            [this](std::uint32_t, const QByteArray& bytes) {
                if (auto terminal = VtTerminal::FromSnapshot(bytes)) {
                    Terminal_.emplace(std::move(*terminal));
                }
            });
        QObject::connect(&Rpc, &RpcClient::OutputReceived, &Rpc,
                         [this](std::uint32_t, const QByteArray& bytes) {
                             Raw += bytes;
                             if (Terminal_) {
                                 Terminal_->Write(bytes);
                             }
                         });
    }

    rpc::Result Call(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> answer = Rpc.Request(method, params);
        if (!answer.isFinished()) {
            QEventLoop loop;
            QFutureWatcher<rpc::Result> watcher;
            QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                             &QEventLoop::quit);
            QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
            watcher.setFuture(answer);
            loop.exec();
        }
        if (!answer.isFinished()) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return answer.result();
    }

    // The path of the OSC 7 URL the terminal holds, decoded; empty if none.
    QString WorkingDirectory() const {
        const QString url =
            Terminal_ ? Terminal_->WorkingDirectory() : QString();
        return url.isEmpty() ? QString()
                             : QUrl::fromEncoded(url.toUtf8()).path();
    }

    // The end of the screen: all that a failure message needs.
    QByteArray Screen() const {
        return Terminal_ ? Terminal_->Dump().value_or("dump failed")
                         : QByteArray();
    }

    QByteArray Tail() const { return Screen().right(400); }

    RpcClient Rpc;
    QByteArray Raw;

private:
    std::optional<VtTerminal> Terminal_;
};

// Sets variables of this process and puts them back.
class EnvironmentGuard {
public:
    void Set(const char* name, const QByteArray& value) {
        Remember(name);
        qputenv(name, value);
    }
    void Unset(const char* name) {
        Remember(name);
        qunsetenv(name);
    }
    ~EnvironmentGuard() {
        for (const auto& [name, value] : Saved_) {
            if (value) {
                qputenv(name, *value);
            } else {
                qunsetenv(name);
            }
        }
    }

private:
    void Remember(const char* name) {
        Saved_.emplace_back(name, qEnvironmentVariableIsSet(name)
                                      ? std::optional(qgetenv(name))
                                      : std::nullopt);
    }
    std::vector<std::pair<const char*, std::optional<QByteArray>>> Saved_;
};

bool WriteFile(const QString& path, const QByteArray& content) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) >= 0;
}

}  // namespace

class ShellIntegrationTest : public QObject {
    Q_OBJECT

private:
    // A shell of a window, with this test's HOME and the user's own file of
    // the shell in it, which sets USERRC_RAN.
    struct Shell {
        std::unique_ptr<Window> Client;
        std::uint32_t Channel = 0;
    };

    bool Start() {
        Server_ = std::make_unique<Server>();
        if (!Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Host_ = std::make_unique<PluginHost>(*Server_, BackendOptions{});
        Channels_ = std::make_unique<SessionChannels>(*Server_, *Host_);
        return true;
    }

    // The files of the user, in a HOME of their own: what each shell reads as
    // its login (or, for fish, its interactive) start.
    bool WriteHome(const QString& shell) {
        const QString home = Dir_->filePath("home");
        const QByteArray prompt = shell == "zsh" ? "PS1='%# '\n" : "PS1='$ '\n";
        if (shell == "zsh") {
            return WriteFile(home + "/.zshenv", "export USERENV_RAN=yes\n") &&
                   WriteFile(home + "/.zshrc",
                             "export USERRC_RAN=yes\n" + prompt);
        }
        if (shell == "bash") {
            return WriteFile(home + "/.bash_profile",
                             "export USERRC_RAN=yes\n" + prompt);
        }
        return WriteFile(home + "/.config/fish/config.fish",
                         "set -gx USERRC_RAN yes\n");
    }

    // Starts the shell in the test's HOME and opens its channel.
    Shell Spawn(const QString& program, const QStringList& arguments) {
        Shell shell;
        shell.Client = std::make_unique<Window>();
        const QFuture<rpc::Result> hello =
            shell.Client->Rpc.Connect(Dir_->filePath("roostd.sock"));
        if (!QTest::qWaitFor([&] { return hello.isFinished(); }, TIMEOUT_MS)) {
            return shell;
        }
        QJsonArray command{program};
        for (const QString& argument : arguments) {
            command.append(argument);
        }
        const rpc::Result spawned = shell.Client->Call(
            "shell.spawn", QJsonObject{{"command", command}});
        if (!spawned) {
            qWarning("shell.spawn: %s",
                     qUtf8Printable(spawned.error().Message));
            return shell;
        }
        const rpc::Result opened = shell.Client->Call(
            "session.open",
            QJsonObject{{"agent", "shell"},
                        {"session", spawned->toObject().value("id")}});
        if (opened) {
            shell.Channel = static_cast<std::uint32_t>(
                opened->toObject().value("channel").toInt());
        }
        return shell;
    }

    static void Send(Shell& shell, const QByteArray& line) {
        shell.Client->Rpc.SendInput(shell.Channel, line + "\n");
    }

    // The environment of the daemon: a HOME of this test, and nothing of
    // the shells' own variables.
    void SetUpEnvironment(EnvironmentGuard& guard) {
        guard.Set("HOME", Dir_->filePath("home").toUtf8());
        guard.Set("XDG_CONFIG_HOME", Dir_->filePath("home/.config").toUtf8());
        guard.Unset("ZDOTDIR");
        guard.Unset("ENV");
        guard.Unset("POSIXLY_CORRECT");
        guard.Unset("XDG_DATA_DIRS");
        guard.Set("TERM", "xterm-256color");
    }

    // The path of an installed shell, or empty.
    static QString Find(const QString& name) {
        return QStandardPaths::findExecutable(name);
    }

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
    }

    void cleanup() {
        Channels_.reset();
        Host_.reset();
        Server_.reset();
    }

    // The arguments and variables each shell is started with.
    void ZshGetsAZdotdirAndKeepsTheUsers() {
        const auto none =
            InjectShellIntegration("/bin/zsh", {"-l"}, DIR, Environment());
        QVERIFY(none);
        QCOMPARE(none->Arguments, QStringList{"-l"});
        QCOMPARE(none->Environment, QStringList{"ZDOTDIR=/scripts/zsh"});
        const auto set = InjectShellIntegration(
            "zsh", {"-l"}, DIR, Environment({{"ZDOTDIR", "/home/u/.zsh"}}));
        QVERIFY(set);
        QCOMPARE(set->Environment,
                 (QStringList{"ZDOTDIR=/scripts/zsh",
                              "ROOST_ZSH_ZDOTDIR=/home/u/.zsh"}));
    }

    void BashGetsAnRcfileAndTheScriptTakesTheLoginOver() {
        const auto login =
            InjectShellIntegration("/usr/bin/bash", {"-l"}, DIR, Environment());
        QVERIFY(login);
        QCOMPARE(login->Arguments,
                 (QStringList{"--rcfile", "/scripts/bash/roost.bash"}));
        QCOMPARE(login->Environment, QStringList{"ROOST_BASH_INJECT=login"});
        const auto plain =
            InjectShellIntegration("bash", {"-i"}, DIR, Environment());
        QVERIFY(plain);
        QCOMPARE(plain->Arguments,
                 (QStringList{"--rcfile", "/scripts/bash/roost.bash", "-i"}));
        QCOMPARE(plain->Environment, QStringList{"ROOST_BASH_INJECT=1"});
    }

    void FishGetsAVendorDirectoryInFrontOfTheDataDirectories() {
        const auto fish =
            InjectShellIntegration("/opt/homebrew/bin/fish", {"-l"}, DIR,
                                   Environment({{"XDG_DATA_DIRS", "/a:/b"}}));
        QVERIFY(fish);
        QCOMPARE(fish->Arguments, QStringList{"-l"});
        QCOMPARE(fish->Environment,
                 (QStringList{"ROOST_FISH_XDG_DIR=/scripts/fish-xdg",
                              "XDG_DATA_DIRS=/scripts/fish-xdg:/a:/b"}));
    }

    void OtherShellsAndOtherArgumentsAreLeftAlone() {
        QVERIFY(!InjectShellIntegration("/bin/sh", {"-l"}, DIR, Environment()));
        QVERIFY(!InjectShellIntegration("/bin/cat", {}, DIR, Environment()));
        QVERIFY(
            !InjectShellIntegration("zsh", {"-c", "ls"}, DIR, Environment()));
        QVERIFY(
            !InjectShellIntegration("bash", {"script.sh"}, DIR, Environment()));
        QVERIFY(
            !InjectShellIntegration("zsh", {"-l"}, QString(), Environment()));
    }

    void TheScriptsAreFoundNextToTheBinaries() {
        const QString directory =
            ShellIntegrationDirectory(QCoreApplication::applicationDirPath());
        QVERIFY2(!directory.isEmpty(), "no shell-integration next to bin/");
        QVERIFY(QFileInfo(directory + "/zsh/.zshenv").isFile());
        QVERIFY(QFileInfo(directory + "/zsh/roost-integration.zsh").isFile());
        QVERIFY(QFileInfo(directory + "/bash/roost.bash").isFile());
        QVERIFY(QFileInfo(directory + "/fish-xdg/fish/vendor_conf.d/"
                                      "roost-shell-integration.fish")
                    .isFile());
    }

    // settings.shellIntegration, from the document at start and from its
    // changes.
    void TheSettingIsReadAtStartAndFollowsTheDocument() {
        QVERIFY(Start());
        const Store store(Dir_->filePath("state"));
        QVERIFY(
            store.Save("settings", QJsonObject{{"shellIntegration", true}}));
        {
            TerminalColorsService service(store, *Server_, Channels_->Pool());
            QVERIFY(Channels_->Pool().ShellIntegration());
            const auto change = [&](const QJsonObject& document) {
                Server_->Bus().Publish("store.changed",
                                       QJsonObject{{"plugin", "settings"},
                                                   {"document", document}});
            };
            change({{"shellIntegration", false}});
            QVERIFY(!Channels_->Pool().ShellIntegration());
            change({{"shellIntegration", true}});
            QVERIFY(Channels_->Pool().ShellIntegration());
            change({});
            QVERIFY(!Channels_->Pool().ShellIntegration());
            change({{"shellIntegration", true}});
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression("settings.shellIntegration is ignored"));
            change({{"shellIntegration", "yes"}});
            QVERIFY(!Channels_->Pool().ShellIntegration());
        }
    }

    void AShellFollowsCdAndMarksPromptsWhenTheSettingIsOn_data() {
        QTest::addColumn<QString>("shell");
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("zsh") << "zsh" << QStringList{"-l"};
        QTest::newRow("bash") << "bash" << QStringList{"-l"};
        QTest::newRow("fish") << "fish" << QStringList{"-l"};
        // The bash of macOS is 3.2, with no PS0.
        QTest::newRow("/bin/bash") << "/bin/bash" << QStringList{"-l"};
    }

    void AShellFollowsCdAndMarksPromptsWhenTheSettingIsOn() {
        QFETCH(QString, shell);
        QFETCH(QStringList, arguments);
        const QString path = shell.startsWith('/') ? shell : Find(shell);
        if (path.isEmpty() || !QFileInfo(path).isExecutable()) {
            QSKIP(qPrintable(shell + " is not installed"));
        }
        const QString name = QFileInfo(path).fileName();
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        QVERIFY(WriteHome(name));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, arguments);
        QVERIFY(sh.Channel);

        // The user's file ran, and none of our variables is left in the
        // environment of what the shell starts.
        Send(sh, "echo rc=$USERRC_RAN");
        QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("rc=yes"),
                                 TIMEOUT_MS);
        if (name == "zsh") {
            Send(sh, "echo env=$USERENV_RAN");
            QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("env=yes"),
                                     TIMEOUT_MS);
        }
        Send(sh,
             "env | grep -cE "
             "'^(ROOST_(ZSH|BASH|FISH)|ZDOTDIR=|ENV=|POSIXLY_CORRECT=)' | "
             "sed s/^/left=/");
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Screen().contains("left=0"),
                                  sh.Client->Tail().constData(), TIMEOUT_MS);

        // cd, to a directory that needs escaping.
        const QString target = Dir_->filePath("a dir é");
        QVERIFY(QDir().mkpath(target));
        Send(sh, "cd '" + target.toUtf8() + "'");
        QTRY_COMPARE_WITH_TIMEOUT(sh.Client->WorkingDirectory(), target,
                                  TIMEOUT_MS);

        // The mark of a command that ends with code 7, and the prompt marks.
        Send(sh, "sh -c 'exit 7'");
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Raw.contains("\x1b]133;D;7\a"),
                                  sh.Client->Raw.right(400).constData(),
                                  TIMEOUT_MS);
        QVERIFY(sh.Client->Raw.contains("\x1b]133;A\a"));
        QVERIFY(sh.Client->Raw.contains("\x1b]133;D;0\a"));
        if (name == "zsh" || name == "fish") {
            QVERIFY(sh.Client->Raw.contains("\x1b]133;C\a"));
        }
        if (name == "zsh" || name == "bash") {
            // The end of the prompt is in the prompt itself.
            QVERIFY(sh.Client->Raw.contains("\x1b]133;B\a"));
        }
    }

    void TheDefaultShellGetsItToo() {
        const QString path = Find("zsh");
        if (path.isEmpty()) {
            QSKIP("zsh is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        guard.Set("SHELL", path.toUtf8());
        QVERIFY(WriteHome("zsh"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        auto client = std::make_unique<Window>();
        const QFuture<rpc::Result> hello =
            client->Rpc.Connect(Dir_->filePath("roostd.sock"));
        QTRY_VERIFY_WITH_TIMEOUT(hello.isFinished(), TIMEOUT_MS);
        const rpc::Result spawned = client->Call("shell.spawn", QJsonObject{});
        QVERIFY(spawned);
        const rpc::Result opened = client->Call(
            "session.open",
            QJsonObject{{"agent", "shell"},
                        {"session", spawned->toObject().value("id")}});
        QVERIFY(opened);
        const auto channel = static_cast<std::uint32_t>(
            opened->toObject().value("channel").toInt());
        const QString target = Dir_->filePath("sub");
        QVERIFY(QDir().mkpath(target));
        client->Rpc.SendInput(channel, "cd '" + target.toUtf8() + "'\n");
        QTRY_COMPARE_WITH_TIMEOUT(client->WorkingDirectory(), target,
                                  TIMEOUT_MS);
    }

    void AShellReportsNothingWhenTheSettingIsOff_data() {
        QTest::addColumn<QString>("shell");
        QTest::newRow("zsh") << "zsh";
        QTest::newRow("bash") << "bash";
    }

    // zsh and bash do not send OSC 7 and OSC 133 of their own, except for
    // Apple Terminal and the like, which the environment of a window shell
    // is not.
    void AShellReportsNothingWhenTheSettingIsOff() {
        QFETCH(QString, shell);
        const QString path = Find(shell);
        if (path.isEmpty()) {
            QSKIP(qPrintable(shell + " is not installed"));
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        guard.Set("TERM_PROGRAM", "roost");
        QVERIFY(WriteHome(shell));
        QVERIFY(Start());
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        const QString target = Dir_->filePath("sub");
        QVERIFY(QDir().mkpath(target));
        Send(sh, "cd '" + target.toUtf8() + "'");
        Send(sh, "echo barrier=$((40 + 2))");
        QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("barrier=42"),
                                 TIMEOUT_MS);
        QVERIFY(!sh.Client->Raw.contains("\x1b]7;"));
        QVERIFY(!sh.Client->Raw.contains("\x1b]133;"));
        QCOMPARE(sh.Client->WorkingDirectory(), QString());
    }

private:
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    std::unique_ptr<PluginHost> Host_;
    std::unique_ptr<SessionChannels> Channels_;
};

}  // namespace roost

QTEST_GUILESS_MAIN(roost::ShellIntegrationTest)
#include "shell_integration_test.moc"
