#pragma once

#include <QString>

#include <optional>

namespace roost {

// The path a plugin manifest names, resolved against the plugin directory, if
// it stays inside it. The check is on the text: a symlink is not followed, as
// the plugin's own code runs as the user anyway. The directory is cleaned
// first (a trailing `/`, `.` and `..` in it); it must be absolute. Refused:
// an absolute or empty path, and any that is the directory itself or leaves it.
std::optional<QString> PathInsidePlugin(const QString& directory,
                                        const QString& path);

}  // namespace roost
