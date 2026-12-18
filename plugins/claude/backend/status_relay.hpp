#pragma once

#include <QString>

#include <expected>
#include <functional>
#include <optional>

// The relay of the status line of Claude Code (ADR 017): the `statusLine`
// command of the person is wrapped so that its input is also copied to a file,
// which the backend reads (TurnLimitsFile). The wrapper is a shell pipeline,
// `tee '<file>' 2>/dev/null | { <original>\nr=$?; cat >/dev/null; exit $r; }`,
// and the original is the text inside it: nothing else is remembered.
namespace roost::claude {

// `command` wrapped; `file` is single-quoted.
QString WrapRelay(const QString& original, const QString& file);

// The original inside a command that has exactly the form of WrapRelay (any
// file), else nullopt.
std::optional<QString> UnwrapRelay(const QString& command);

// The original of a person who has no status line.
inline constexpr QLatin1StringView NO_STATUS_LINE{":"};

struct RelayState {
    bool On = false;
    // There is a status line of the person (not the `:` of the relay that
    // made one).
    bool HasCommand = false;
    bool operator==(const RelayState&) const = default;
};
using RelayResult = std::expected<RelayState, QString>;

// `$CLAUDE_CONFIG_DIR/settings.json`, else `~/.claude/settings.json`.
QString UserSettingsPath();

// The state, read from `settings` every time. An error names the file.
RelayResult RelayStatus(const QString& settings);

// Wraps the `statusLine.command` of `settings` (making one, `:`, when there is
// none) and makes the directory of `file` (0700). `beforeWrite` is a seam of
// the tests: called after the edit is made and before the file is written.
RelayResult TurnRelayOn(const QString& settings, const QString& file,
                        const std::function<void()>& beforeWrite = {});

// Puts the original back (removes `statusLine` when there was none) and
// deletes `file`.
RelayResult TurnRelayOff(const QString& settings, const QString& file,
                         const std::function<void()>& beforeWrite = {});

}  // namespace roost::claude
