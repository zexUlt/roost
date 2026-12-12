#include "core/login_shell.hpp"

#include <QDir>
#include <QFileInfo>

#include <pwd.h>
#include <unistd.h>

namespace roost {

QString SystemPasswdShell() {
    const passwd* entry = ::getpwuid(::getuid());
    return entry ? QString::fromLocal8Bit(entry->pw_shell) : QString();
}

bool UsableShell(const QString& path) {
    const QFileInfo info(path);
    return QDir::isAbsolutePath(path) && info.isFile() && info.isExecutable() &&
           info.fileName() != QStringLiteral("nologin") &&
           info.fileName() != QStringLiteral("false");
}

QString LoginShell(const QString& passwdShell, const QString& envShell) {
    for (const QString& shell : {passwdShell, envShell}) {
        if (UsableShell(shell)) {
            return shell;
        }
    }
    return QStringLiteral("/bin/sh");
}

}  // namespace roost
