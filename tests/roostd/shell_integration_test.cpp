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
        // Never the passwd shell of the real account: $SHELL stands for it.
        Channels_->SetPasswdShell([] { return QString(); });
        return true;
    }

    // A directory of scripts of the layout of shell-integration, empty files
    // in it, except for `without`.
    QString Scripts(const QString& without = QString()) {
        const QString dir = Dir_->filePath("scripts");
        for (const QString& file :
             {QStringLiteral("zsh/.zshenv"),
              QStringLiteral("zsh/roost-integration.zsh"),
              QStringLiteral("bash/roost.bash"),
              QStringLiteral("fish-xdg/fish/vendor_conf.d/"
                             "roost-shell-integration.fish")}) {
            if (file == without) {
                QFile::remove(dir + "/" + file);
            } else if (!QFileInfo::exists(dir + "/" + file)) {
                WriteFile(dir + "/" + file, "");
            }
        }
        return dir;
    }

    // The files of the user, in a HOME of their own: what each shell reads as
    // its login (or, for fish, its interactive) start. `more` goes at the end
    // of the file that sets the prompt.
    // Ubuntu's /etc/zsh/zshrc runs compinit, which on the CI runner asks about
    // insecure directories and takes the first key the test types as the
    // answer; Debian's zshrc skips it with this variable.
    static constexpr const char* ZSHENV =
        "export USERENV_RAN=yes\nskip_global_compinit=1\n";

    bool WriteHome(const QString& shell, const QByteArray& more = {}) {
        const QString home = Dir_->filePath("home");
        const QByteArray prompt = shell == "zsh" ? "PS1='%# '\n" : "PS1='$ '\n";
        if (shell == "zsh") {
            return WriteFile(home + "/.zshenv", ZSHENV) &&
                   WriteFile(home + "/.zshrc",
                             "export USERRC_RAN=yes\n" + prompt + more);
        }
        if (shell == "bash") {
            return WriteFile(home + "/.bash_profile",
                             "export USERRC_RAN=yes\n" + prompt + more) &&
                   WriteFile(
                       home + "/.bash_logout",
                       "echo logout > '" + home.toUtf8() + "/logout.out'\n");
        }
        return WriteFile(home + "/.config/fish/config.fish",
                         "set -gx USERRC_RAN yes\n" + more);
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
        // No program: the default shell (the passwd one first), -l.
        const rpc::Result spawned = shell.Client->Call(
            "shell.spawn", program.isEmpty()
                               ? QJsonObject{}
                               : QJsonObject{{"command", command}});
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
        const QString dir = Scripts();
        const auto none =
            InjectShellIntegration("/bin/zsh", {"-l"}, dir, Environment());
        QVERIFY(none);
        QCOMPARE(none->Arguments, QStringList{"-l"});
        QCOMPARE(none->Environment, QStringList{"ZDOTDIR=" + dir + "/zsh"});
        const auto set = InjectShellIntegration(
            "zsh", {"-l"}, dir, Environment({{"ZDOTDIR", "/home/u/.zsh"}}));
        QVERIFY(set);
        QCOMPARE(set->Environment,
                 (QStringList{"ZDOTDIR=" + dir + "/zsh",
                              "ROOST_ZSH_ZDOTDIR=/home/u/.zsh"}));
    }

    void BashStartsInPosixModeWithOurScriptAsEnv() {
        const QString path = Find("bash");
        if (path.isEmpty() || BashMajorVersion(path) < 4) {
            QSKIP("no bash 4 or newer");
        }
        const QString dir = Scripts();
        const auto login =
            InjectShellIntegration(path, {"-l"}, dir, Environment());
        QVERIFY(login);
        QCOMPARE(login->Arguments, (QStringList{"--posix", "-l"}));
        QCOMPARE(login->Environment,
                 (QStringList{"ENV=" + dir + "/bash/roost.bash",
                              "ROOST_BASH_INJECT=1"}));
        const auto plain = InjectShellIntegration(
            "bash", {"-i"}, dir, Environment({{"ENV", "/home/u/env.sh"}}));
        QVERIFY(plain);
        QCOMPARE(plain->Arguments, (QStringList{"--posix", "-i"}));
        QCOMPARE(plain->Environment,
                 (QStringList{"ENV=" + dir + "/bash/roost.bash",
                              "ROOST_BASH_INJECT=1",
                              "ROOST_BASH_ENV=/home/u/env.sh"}));
        // The user asked for POSIX mode himself.
        QVERIFY(!InjectShellIntegration(
            path, {"-l"}, dir, Environment({{"POSIXLY_CORRECT", "y"}})));
    }

    void BashOlderThan4AndUnknownBashGetNothing() {
        // The bash of macOS is 3.2; it reads no ENV in POSIX mode.
        if (QFileInfo("/bin/bash").isExecutable() &&
            BashMajorVersion("/bin/bash") < 4) {
            QVERIFY(!InjectShellIntegration("/bin/bash", {"-l"}, Scripts(),
                                            Environment()));
        }
        QVERIFY(!InjectShellIntegration("/no/such/bash", {"-l"}, Scripts(),
                                        Environment()));
        QCOMPARE(BashMajorVersion("/no/such/bash"), 0);
    }

    void FishGetsAVendorDirectoryInFrontOfTheDataDirectories() {
        const QString dir = Scripts();
        const auto fish =
            InjectShellIntegration("/opt/homebrew/bin/fish", {"-l"}, dir,
                                   Environment({{"XDG_DATA_DIRS", "/a:/b"}}));
        QVERIFY(fish);
        QCOMPARE(fish->Arguments, QStringList{"-l"});
        QCOMPARE(fish->Environment,
                 (QStringList{"ROOST_FISH_XDG_DIR=" + dir + "/fish-xdg",
                              "XDG_DATA_DIRS=" + dir + "/fish-xdg:/a:/b"}));
    }

    // fish reads the two default directories when the variable is unset, so
    // they are named, and the script gets a marker to unset the variable.
    void FishWithNoDataDirectoriesGetsTheDefaultsAndAMarker() {
        const QString dir = Scripts();
        const auto fish =
            InjectShellIntegration("fish", {"-l"}, dir, Environment());
        QVERIFY(fish);
        QCOMPARE(fish->Environment,
                 (QStringList{"ROOST_FISH_XDG_DIR=" + dir + "/fish-xdg",
                              "XDG_DATA_DIRS=" + dir +
                                  "/fish-xdg:/usr/local/share:/usr/share",
                              "ROOST_FISH_XDG_UNSET=1"}));
    }

    // A directory without the file a shell starts from: no injection, the
    // shell starts as it would without us.
    void ADirectoryWithoutTheEntryFileOfTheShellGetsNothing_data() {
        QTest::addColumn<QString>("shell");
        QTest::addColumn<QString>("file");
        QTest::newRow("zsh") << "zsh" << "zsh/.zshenv";
        QTest::newRow("zsh script") << "zsh" << "zsh/roost-integration.zsh";
        QTest::newRow("bash") << "bash" << "bash/roost.bash";
        QTest::newRow("fish")
            << "fish"
            << "fish-xdg/fish/vendor_conf.d/roost-shell-integration.fish";
    }

    void ADirectoryWithoutTheEntryFileOfTheShellGetsNothing() {
        QFETCH(QString, shell);
        QFETCH(QString, file);
        QString program = shell;
        if (shell == "bash") {
            program = Find("bash");
            if (program.isEmpty() || BashMajorVersion(program) < 4) {
                QSKIP("no bash 4 or newer");
            }
        }
        QVERIFY(
            InjectShellIntegration(program, {"-l"}, Scripts(), Environment()));
        QVERIFY(!InjectShellIntegration(program, {"-l"}, Scripts(file),
                                        Environment()));
    }

    void OtherShellsAndOtherArgumentsAreLeftAlone() {
        const QString dir = Scripts();
        QVERIFY(!InjectShellIntegration("/bin/sh", {"-l"}, dir, Environment()));
        QVERIFY(!InjectShellIntegration("/bin/cat", {}, dir, Environment()));
        QVERIFY(
            !InjectShellIntegration("zsh", {"-c", "ls"}, dir, Environment()));
        QVERIFY(
            !InjectShellIntegration("bash", {"script.sh"}, dir, Environment()));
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
        // The bash of macOS is 3.2: started as it is, with no integration.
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
        // bash 3.2 gets nothing: it must start as it would without us.
        const bool injected = name != "bash" || BashMajorVersion(path) >= 4;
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
        QTRY_VERIFY2_WITH_TIMEOUT(
            sh.Client->Screen().contains("rc=yes"),
            sh.Client->Raw.right(600).toPercentEncoding().constData(),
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

        // cd, to a directory that needs escaping. (Without integration only
        // fish 4 and newer reports it, by itself.)
        const QString target = Dir_->filePath("a dir é");
        QVERIFY(QDir().mkpath(target));
        Send(sh, "cd '" + target.toUtf8() + "'");
        if (injected) {
            QTRY_COMPARE_WITH_TIMEOUT(sh.Client->WorkingDirectory(), target,
                                      TIMEOUT_MS);
        }

        // The mark of a command that ends with code 7, and the prompt marks.
        Send(sh, "sh -c 'exit 7'");
        if (!injected) {
            Send(sh, "echo barrier=$((40 + 2))");
            QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("barrier=42"),
                                     TIMEOUT_MS);
            QVERIFY(!sh.Client->Raw.contains("\x1b]7;"));
            QVERIFY(!sh.Client->Raw.contains("\x1b]133;"));
            return;
        }
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Raw.contains("\x1b]133;D;7"),
                                  sh.Client->Raw.right(400).constData(),
                                  TIMEOUT_MS);
        QVERIFY(sh.Client->Raw.contains("\x1b]133;A"));
        QVERIFY(sh.Client->Raw.contains("\x1b]133;D;0"));
        if (name == "zsh" || name == "fish") {
            QVERIFY(sh.Client->Raw.contains("\x1b]133;C"));
        }
        if (name == "zsh" || name == "bash") {
            // The end of the prompt is in the prompt itself.
            QVERIFY(sh.Client->Raw.contains("\x1b]133;B"));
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

    // The user's .zshenv runs at the top level, as without integration: what
    // it declares stays, its loop variables are its own, and an EXIT trap
    // waits for the exit.
    void ZshKeepsWhatTheUsersZshenvDeclares() {
        const QString path = Find("zsh");
        if (path.isEmpty()) {
            QSKIP("zsh is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        QVERIFY(WriteHome("zsh"));
        const QString home = Dir_->filePath("home");
        QVERIFY(WriteFile(home + "/.zshenv",
                          QByteArray(ZSHENV) +
                              "typeset -U path; path=(/x $path)\n"
                              "typeset MYVAR=x\n"
                              "for dir in a; do :; done\n"
                              "trap 'echo fired > " +
                              home.toUtf8() + "/trap.out' EXIT\n"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        Send(sh, "echo hasx=$([[ ${path[(r)/x]} == /x ]] && echo y)");
        Send(sh, "echo myvar=$MYVAR uniq=${(t)path}");
        Send(sh,
             "echo trap=$([[ -e " + home.toUtf8() + "/trap.out ]] && echo y)");
        Send(sh, "echo barrier=$((40 + 2))");
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Screen().contains("barrier=42"),
                                  sh.Client->Tail().constData(), TIMEOUT_MS);
        const QByteArray screen = sh.Client->Screen();
        QVERIFY2(screen.contains("hasx=y"),
                 sh.Client->Raw.right(600).toPercentEncoding().constData());
        QVERIFY2(screen.contains("myvar=x uniq=array-tied-unique-special"),
                 screen.constData());
        QVERIFY2(!screen.contains("trap=y"), screen.constData());
        QVERIFY2(!screen.contains("no such file"), screen.constData());
        const QString target = Dir_->filePath("sub");
        QVERIFY(QDir().mkpath(target));
        Send(sh, "cd '" + target.toUtf8() + "'");
        QTRY_COMPARE_WITH_TIMEOUT(sh.Client->WorkingDirectory(), target,
                                  TIMEOUT_MS);
    }

    // The ZDOTDIR the user had is the one the shell and its children see, and
    // the files in it are the ones that run.
    void ZshKeepsTheUsersZdotdir() {
        const QString path = Find("zsh");
        if (path.isEmpty()) {
            QSKIP("zsh is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        const QString zdotdir = Dir_->filePath("home/zd");
        guard.Set("ZDOTDIR", zdotdir.toUtf8());
        QVERIFY(WriteFile(zdotdir + "/.zshenv", ZSHENV));
        QVERIFY(WriteFile(zdotdir + "/.zshrc",
                          "export USERRC_RAN=yes\nPS1='%# '\n"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        Send(sh, "[[ $ZDOTDIR == */home/zd ]] && echo zd=same");
        Send(sh, "echo rc=$USERRC_RAN env=$USERENV_RAN");
        Send(sh, "env | grep -c '^ROOST_ZSH' | sed s/^/left=/");
        QTRY_VERIFY2_WITH_TIMEOUT(
            sh.Client->Screen().contains("left=0") &&
                sh.Client->Screen().contains("zd=same") &&
                sh.Client->Screen().contains("rc=yes env=yes"),
            sh.Client->Tail().constData(), TIMEOUT_MS);
    }

    void FishKeepsTheDataDirectoriesTheUserHad_data() {
        QTest::addColumn<QByteArray>("dirs");
        QTest::addColumn<QByteArray>("expected");
        QTest::newRow("unset") << QByteArray() << QByteArray("n=0");
        QTest::newRow("set")
            << QByteArray("/a:/b") << QByteArray("got=XDG_DATA_DIRS=/a:/b");
    }

    void FishKeepsTheDataDirectoriesTheUserHad() {
        QFETCH(QByteArray, dirs);
        QFETCH(QByteArray, expected);
        const QString path = Find("fish");
        if (path.isEmpty()) {
            QSKIP("fish is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        if (!dirs.isEmpty()) {
            guard.Set("XDG_DATA_DIRS", dirs);
        }
        QVERIFY(WriteHome("fish"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        // snapd's vendor_conf.d on Ubuntu sets the variable after ours, its
        // own directory and the XDG defaults: those are dropped only when
        // snapd's directory is there, so elsewhere a leaked default counts.
        Send(sh,
             dirs.isEmpty()
                 ? "set -l d (string split : -- $XDG_DATA_DIRS); "
                   "if contains /var/lib/snapd/desktop $d; "
                   "set d (string match -rv -- "
                   "'^(/var/lib/snapd/desktop|/usr/local/share|/usr/share)$' "
                   "$d); end; count $d | sed s/^/n=/"
                 : "env | grep '^XDG_DATA_DIRS=' | sed s/^/got=/");
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Screen().contains(expected),
                                  sh.Client->Tail().constData(), TIMEOUT_MS);
    }

    // A conf.d snippet of the user that runs before ours and changes
    // XDG_DATA_DIRS keeps its change.
    void FishKeepsWhatTheUserConfSnippetDidToTheDataDirectories_data() {
        QTest::addColumn<QByteArray>("dirs");
        QTest::addColumn<QByteArray>("expected");
        QTest::newRow("unset") << QByteArray() << QByteArray("got=/extra;");
        QTest::newRow("set")
            << QByteArray("/a:/b") << QByteArray("got=/extra:/a:/b;");
    }

    void FishKeepsWhatTheUserConfSnippetDidToTheDataDirectories() {
        QFETCH(QByteArray, dirs);
        QFETCH(QByteArray, expected);
        const QString path = Find("fish");
        if (path.isEmpty()) {
            QSKIP("fish is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        if (!dirs.isEmpty()) {
            guard.Set("XDG_DATA_DIRS", dirs);
        }
        QVERIFY(WriteHome("fish"));
        QVERIFY(
            WriteFile(Dir_->filePath("home/.config/fish/conf.d/00-env.fish"),
                      "set -gx XDG_DATA_DIRS /extra $XDG_DATA_DIRS\n"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        // Without snapd's directory, which a system snippet appends on Ubuntu.
        Send(sh,
             "printf 'got=%s;\\n' (string split : -- $XDG_DATA_DIRS"
             " | string match -v -- /var/lib/snapd/desktop | string join :)");
        QTRY_VERIFY2_WITH_TIMEOUT(sh.Client->Screen().contains(expected),
                                  sh.Client->Tail().constData(), TIMEOUT_MS);
    }

    // fish 4 sends OSC 7 and OSC 133 itself: our script adds no hooks to it.
    void FishGetsHooksOnlyBefore4() {
        const QString path = Find("fish");
        if (path.isEmpty()) {
            QSKIP("fish is not installed");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        QVERIFY(WriteHome("fish"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        Send(sh, "echo major=(string split . -- $version)[1]");
        Send(sh, "echo hook=(functions -q _roost_osc7; and echo y; or echo n)");
        QTRY_VERIFY_WITH_TIMEOUT(
            QRegularExpression("hook=[yn]")
                .match(QString::fromUtf8(sh.Client->Screen()))
                .hasMatch(),
            TIMEOUT_MS);
        const QByteArray screen = sh.Client->Screen();
        const auto major =
            QRegularExpression("major=(\\d+)").match(QString::fromUtf8(screen));
        QVERIFY2(major.hasMatch(), screen.right(300).constData());
        QVERIFY2(screen.contains(major.captured(1).toInt() >= 4 ? "hook=n"
                                                                : "hook=y"),
                 screen.constData());
    }

    // The default shell of the window (the passwd one first) runs with -l: for
    // bash it stays a login shell, with the logout of the user.
    void BashStaysALoginShell() {
        const QString path = Find("bash");
        if (path.isEmpty() || BashMajorVersion(path) < 4) {
            QSKIP("no bash 4 or newer");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        guard.Set("SHELL", path.toUtf8());
        QVERIFY(WriteHome("bash"));
        QVERIFY(WriteFile(Dir_->filePath("home/.bash_history"),
                          "echo older-command\n"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn({}, {});
        QVERIFY(sh.Channel);
        Send(sh,
             "echo login=$(shopt -q login_shell && echo y || echo n) "
             "rc=$USERRC_RAN");
        QTRY_VERIFY2_WITH_TIMEOUT(
            sh.Client->Screen().contains("login=y rc=yes"),
            sh.Client->Tail().constData(), TIMEOUT_MS);
        // POSIX mode sets HISTFILE to ~/.sh_history and turns inherit_errexit
        // on; a normal bash has neither.
        Send(sh, "echo hf=${HISTFILE##*/}");
        Send(sh, "shopt -q inherit_errexit && echo ie=on || echo ie=off");
        Send(sh, "echo old=$(history | grep -c older-comman[d])");
        QTRY_VERIFY2_WITH_TIMEOUT(
            sh.Client->Screen().contains("hf=.bash_history") &&
                sh.Client->Screen().contains("ie=off") &&
                sh.Client->Screen().contains("old=1"),
            sh.Client->Tail().constData(), TIMEOUT_MS);
        // `logout` is only for a login shell; it runs ~/.bash_logout.
        Send(sh, "logout");
        QTRY_VERIFY_WITH_TIMEOUT(
            QFileInfo::exists(Dir_->filePath("home/logout.out")), TIMEOUT_MS);
    }

    void ACommandIsClosedByDOnlyOnce_data() {
        QTest::addColumn<QString>("shell");
        QTest::newRow("zsh") << "zsh";
        QTest::newRow("bash") << "bash";
    }

    // An empty line sends no D: the command of the last D has been closed.
    void ACommandIsClosedByDOnlyOnce() {
        QFETCH(QString, shell);
        const QString path = Find(shell);
        if (path.isEmpty() || (shell == "bash" && BashMajorVersion(path) < 5)) {
            QSKIP(qPrintable("no " + shell + " to test"));
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        QVERIFY(WriteHome(shell));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        Send(sh, "false");
        QTRY_VERIFY2_WITH_TIMEOUT(
            sh.Client->Raw.contains("\x1b]133;D;1\a"),
            sh.Client->Raw.right(600).toPercentEncoding().constData(),
            TIMEOUT_MS);
        Send(sh, "");
        Send(sh, "echo barrier=$((40 + 2))");
        QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("barrier=42"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Raw.contains("\x1b]133;D;0"),
                                 TIMEOUT_MS);
        QCOMPARE(sh.Client->Raw.count("\x1b]133;D;1\a"), 1);
        QCOMPARE(sh.Client->Raw.count("\x1b]133;D;"), 2);
    }

    // A PROMPT_COMMAND that builds PS1 (a prompt theme) does not drop the
    // mark of the prompt's end: ours is added after it.
    void BashMarksThePromptACommandOfTheUserBuilds() {
        const QString path = Find("bash");
        if (path.isEmpty() || BashMajorVersion(path) < 4) {
            QSKIP("no bash 4 or newer");
        }
        EnvironmentGuard guard;
        SetUpEnvironment(guard);
        QVERIFY(WriteHome("bash", "PROMPT_COMMAND='PS1=\"custom> \"'\n"));
        QVERIFY(Start());
        Channels_->Pool().SetShellIntegration(true);
        Shell sh = Spawn(path, {"-l"});
        QVERIFY(sh.Channel);
        Send(sh, "echo barrier=$((40 + 2))");
        QTRY_VERIFY_WITH_TIMEOUT(sh.Client->Screen().contains("barrier=42"),
                                 TIMEOUT_MS);
        QVERIFY2(sh.Client->Raw.contains("custom> \x1b]133;B\a"),
                 sh.Client->Raw.right(400).constData());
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
