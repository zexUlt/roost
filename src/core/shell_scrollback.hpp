#pragma once

#include <QJsonObject>
#include <QString>

#include <cstddef>

namespace roost {

// The history of shell terminals (design.md §8): settings.shellScrollbackLines,
// a whole number of lines from 0 (no history) to MAX_SHELL_SCROLLBACK_LINES.
// Both ends read it with this function, so that roostd's terminal and the
// window's copy keep the same rows.
inline constexpr std::size_t DEFAULT_SHELL_SCROLLBACK_LINES = 10000;
inline constexpr std::size_t MAX_SHELL_SCROLLBACK_LINES = 1000000;

struct ShellScrollback {
    std::size_t Lines = DEFAULT_SHELL_SCROLLBACK_LINES;
    // Not empty when the document has the key, but not a usable value: the
    // default is used and the text says so.
    QString Problem;
};

ShellScrollback ReadShellScrollback(const QJsonObject& settings);

}  // namespace roost
