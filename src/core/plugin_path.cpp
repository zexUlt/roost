#include "core/plugin_path.hpp"

#include <QDir>

namespace roost {

std::optional<QString> PathInsidePlugin(const QString& directory,
                                        const QString& path) {
    if (directory.isEmpty() || !QDir::isAbsolutePath(directory) ||
        path.isEmpty() || QDir::isAbsolutePath(path)) {
        return std::nullopt;
    }
    const QString root = QDir::cleanPath(directory);
    const QString resolved = QDir::cleanPath(root + u'/' + path);
    const QString prefix = root.endsWith(u'/') ? root : root + u'/';
    if (!resolved.startsWith(prefix) || resolved.size() == prefix.size()) {
        return std::nullopt;
    }
    return resolved;
}

}  // namespace roost
