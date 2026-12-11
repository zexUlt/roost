#include "roostd/shell_integration.hpp"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

namespace roost {

namespace {

bool IsShellFlag(const QString& argument) {
    return argument == QStringLiteral("-l") ||
           argument == QStringLiteral("--login") ||
           argument == QStringLiteral("-i") ||
           argument == QStringLiteral("--interactive");
}

bool HasFile(const QString& directory, const QString& relative) {
    return QFileInfo(directory + QLatin1Char('/') + relative).isFile();
}

}  // namespace

int BashMajorVersion(const QString& program) {
    const QString path = QFileInfo(program).isAbsolute()
                             ? program
                             : QStandardPaths::findExecutable(program);
    if (path.isEmpty()) {
        return 0;
    }
    static QMutex mutex;
    static QHash<QString, int> versions;
    const QMutexLocker locker(&mutex);
    if (const auto known = versions.constFind(path); known != versions.end()) {
        return *known;
    }
    int version = 0;
    QProcess process;
    process.start(path, {QStringLiteral("--version")});
    if (process.waitForFinished(5000) &&
        process.exitStatus() == QProcess::NormalExit) {
        const auto match =
            QRegularExpression(QStringLiteral(R"(version (\d+)\.)"))
                .match(QString::fromUtf8(process.readAllStandardOutput()));
        if (match.hasMatch()) {
            version = match.captured(1).toInt();
        }
    } else {
        process.kill();
        process.waitForFinished(1000);
    }
    versions.insert(path, version);
    return version;
}

std::optional<ShellInjection> InjectShellIntegration(
    const QString& program, const QStringList& arguments,
    const QString& directory, const QProcessEnvironment& environment) {
    if (directory.isEmpty()) {
        return std::nullopt;
    }
    for (const QString& argument : arguments) {
        if (!IsShellFlag(argument)) {
            return std::nullopt;
        }
    }
    QString name = QFileInfo(program).fileName();
    if (name.startsWith('-')) {
        name.remove(0, 1);
    }
    ShellInjection injection{.Arguments = arguments, .Environment = {}};
    if (name == QStringLiteral("zsh")) {
        // Without our .zshenv zsh would start without the user's files.
        if (!HasFile(directory, QStringLiteral("zsh/.zshenv")) ||
            !HasFile(directory, QStringLiteral("zsh/roost-integration.zsh"))) {
            return std::nullopt;
        }
        injection.Environment
            << QStringLiteral("ZDOTDIR=") + directory + QStringLiteral("/zsh");
        if (environment.contains(QStringLiteral("ZDOTDIR"))) {
            injection.Environment
                << QStringLiteral("ROOST_ZSH_ZDOTDIR=") +
                       environment.value(QStringLiteral("ZDOTDIR"));
        }
        return injection;
    }
    if (name == QStringLiteral("bash")) {
        // bash reads ENV in POSIX mode, and stays a login shell with -l; bash
        // 3.2 does not read ENV there, so it starts as it would without us.
        // POSIXLY_CORRECT is the user's own choice of POSIX mode.
        const QString script = directory + QStringLiteral("/bash/roost.bash");
        if (!QFileInfo(script).isFile() ||
            environment.contains(QStringLiteral("POSIXLY_CORRECT")) ||
            BashMajorVersion(program) < 4) {
            return std::nullopt;
        }
        injection.Arguments = QStringList{QStringLiteral("--posix")}
                              << arguments;
        injection.Environment << QStringLiteral("ENV=") + script
                              << QStringLiteral("ROOST_BASH_INJECT=1");
        if (environment.contains(QStringLiteral("ENV"))) {
            injection.Environment
                << QStringLiteral("ROOST_BASH_ENV=") +
                       environment.value(QStringLiteral("ENV"));
        }
        return injection;
    }
    if (name == QStringLiteral("fish")) {
        if (!HasFile(directory,
                     QStringLiteral("fish-xdg/fish/vendor_conf.d/"
                                    "roost-shell-integration.fish"))) {
            return std::nullopt;
        }
        const QString ours = directory + QStringLiteral("/fish-xdg");
        injection.Environment << QStringLiteral("ROOST_FISH_XDG_DIR=") + ours;
        if (environment.contains(QStringLiteral("XDG_DATA_DIRS"))) {
            injection.Environment
                << QStringLiteral("XDG_DATA_DIRS=") + ours + QLatin1Char(':') +
                       environment.value(QStringLiteral("XDG_DATA_DIRS"));
        } else {
            // fish reads these two directories when the variable is unset;
            // the script unsets the variable again.
            injection.Environment
                << QStringLiteral("XDG_DATA_DIRS=") + ours +
                       QStringLiteral(":/usr/local/share:/usr/share")
                << QStringLiteral("ROOST_FISH_XDG_UNSET=1");
        }
        return injection;
    }
    return std::nullopt;
}

QString ShellIntegrationDirectory(const QString& applicationDirectory) {
    for (const QString& relative :
         {QStringLiteral("/../Resources/shell-integration"),
          QStringLiteral("/../share/roost/shell-integration"),
          QStringLiteral("/../shell-integration")}) {
        const QString candidate =
            QDir::cleanPath(applicationDirectory + relative);
        if (QFileInfo(candidate).isDir()) {
            return candidate;
        }
    }
    return {};
}

}  // namespace roost
