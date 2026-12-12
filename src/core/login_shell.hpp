#pragma once

#include <QString>

namespace roost {

// The shell of the user in passwd (the Directory Services UserShell on macOS).
QString SystemPasswdShell();

// An absolute path of an executable file that is not a nologin or false: what
// a shell can be started from. /etc/shells is not consulted, valid shells
// (Homebrew bash) are often not in it.
bool UsableShell(const QString& path);

// The login shell: the passwd one, else `envShell` ($SHELL; whoever started
// the process chose it, so it is accidental), else /bin/sh; an unusable
// candidate falls through. Shared by roostd (the window shell) and the window
// (the login environment), so both are the same shell.
QString LoginShell(const QString& passwdShell, const QString& envShell);

}  // namespace roost
