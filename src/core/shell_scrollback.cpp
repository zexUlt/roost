#include "core/shell_scrollback.hpp"

#include <QJsonValue>

#include <cmath>

namespace roost {

ShellScrollback ReadShellScrollback(const QJsonObject& settings) {
    const QJsonValue value =
        settings.value(QStringLiteral("shellScrollbackLines"));
    if (value.isUndefined()) {
        return {};
    }
    const double lines = value.toDouble(-1);
    if (!value.isDouble() || lines < 0 ||
        lines > static_cast<double>(MAX_SHELL_SCROLLBACK_LINES) ||
        lines != std::floor(lines)) {
        return {
            .Lines = DEFAULT_SHELL_SCROLLBACK_LINES,
            .Problem = QStringLiteral(
                           "settings.shellScrollbackLines is ignored: it must "
                           "be a whole number from 0 to %1; %2 lines are kept")
                           .arg(MAX_SHELL_SCROLLBACK_LINES)
                           .arg(DEFAULT_SHELL_SCROLLBACK_LINES)};
    }
    return {.Lines = static_cast<std::size_t>(lines), .Problem = {}};
}

}  // namespace roost
