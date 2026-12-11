#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <optional>

namespace roost {

// How a window shell is started so that it reports its directory (OSC 7) and
// its prompt marks (OSC 133) while settings.shellIntegration is on
// (design.md §3, "Оболочка окна"). The scripts live in the directory that
// ShellIntegrationDirectory finds.
struct ShellInjection {
    // The arguments to start the program with, instead of the given ones.
    QStringList Arguments;
    // PtySpec::Environment entries to add.
    QStringList Environment;
};

// The injection for zsh, bash or fish, by the name of the program. Nothing for
// another program, for arguments other than -l, --login, -i, --interactive
// (a script or -c is not a shell to watch). `environment` is the one the shell
// inherits.
std::optional<ShellInjection> InjectShellIntegration(
    const QString& program, const QStringList& arguments,
    const QString& directory, const QProcessEnvironment& environment);

// The directory of the scripts next to the application: Resources/
// shell-integration in the macOS bundle, share/roost/shell-integration of the
// Linux prefix, shell-integration next to bin/ in a build tree. Empty if it is
// not there.
QString ShellIntegrationDirectory(const QString& applicationDirectory);

}  // namespace roost
