#include "roostd/shell_integration.hpp"

#include <QDir>
#include <QFileInfo>

namespace roost {

namespace {

bool IsShellFlag(const QString& argument) {
    return argument == QStringLiteral("-l") ||
           argument == QStringLiteral("--login") ||
           argument == QStringLiteral("-i") ||
           argument == QStringLiteral("--interactive");
}

bool IsLoginFlag(const QString& argument) {
    return argument == QStringLiteral("-l") ||
           argument == QStringLiteral("--login");
}

}  // namespace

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
        // The script reads the files of a login or interactive shell itself,
        // so -l goes to it.
        bool login = false;
        injection.Arguments = {QStringLiteral("--rcfile"),
                               directory + QStringLiteral("/bash/roost.bash")};
        for (const QString& argument : arguments) {
            if (IsLoginFlag(argument)) {
                login = true;
            } else {
                injection.Arguments << argument;
            }
        }
        injection.Environment
            << QStringLiteral("ROOST_BASH_INJECT=") +
                   (login ? QStringLiteral("login") : QStringLiteral("1"));
        return injection;
    }
    if (name == QStringLiteral("fish")) {
        const QString ours = directory + QStringLiteral("/fish-xdg");
        injection.Environment
            << QStringLiteral("ROOST_FISH_XDG_DIR=") + ours
            << QStringLiteral("XDG_DATA_DIRS=") + ours + QLatin1Char(':') +
                   environment.value(
                       QStringLiteral("XDG_DATA_DIRS"),
                       QStringLiteral("/usr/local/share:/usr/share"));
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
