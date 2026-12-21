#pragma once

#include <QString>

#include <expected>
#include <functional>
#include <optional>
#include <utility>

// The relay of the status line of Claude Code (ADR 017): the `statusLine`
// command of the person is wrapped so that its input is also copied to a file,
// which the backend reads (TurnLimitsFile). The wrapper is a shell prelude that
// writes the whole input to a file beside the target, moves it over the target
// and `exec`s `/bin/sh -c '<original>'` with that file as stdin: the original
// is the text in the last quotes, and nothing else is remembered.
namespace roost::claude {

// `command` wrapped; `file` and the original are single-quoted.
QString WrapRelay(const QString& original, const QString& file);

struct Relay {
    QString File;
    QString Original;
};

// The file and the original of a command that has exactly the form of
// WrapRelay, else nullopt.
std::optional<Relay> ParseRelay(const QString& command);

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
    // This call edited settings.json (not part of the comparison).
    bool Changed = false;
    bool operator==(const RelayState& other) const {
        return On == other.On && HasCommand == other.HasCommand;
    }
};
// Why a call failed: `Message` names the file. `InvalidJson`: settings.json
// does not parse, the one failure that only the person's edit mends.
struct RelayError {
    // NOLINTNEXTLINE(google-explicit-constructor): a message is an error.
    RelayError(QString message, bool invalidJson = false)
        : Message(std::move(message)), InvalidJson(invalidJson) {}
    QString Message;
    bool InvalidJson = false;
};
using RelayResult = std::expected<RelayState, RelayError>;

// `$CLAUDE_CONFIG_DIR/settings.json`, else `~/.claude/settings.json`.
QString UserSettingsPath();

// The state, read from `settings` every time; a wrapper of another `file` is
// not on. An error names the file. Empty `file`: any wrapper is on.
RelayResult RelayStatus(const QString& settings, const QString& file);

// Wraps the `statusLine.command` of `settings` (making one, `:`, when there is
// none) and makes the directory of `file` (0700). `beforeWrite` is a seam of
// the tests: called after the edit is made and before the file is written.
RelayResult TurnRelayOn(const QString& settings, const QString& file,
                        const std::function<void()>& beforeWrite = {});

// Puts the original back (removes `statusLine` when there was none) and
// deletes `file`, wrapper or not.
RelayResult TurnRelayOff(const QString& settings, const QString& file,
                         const std::function<void()>& beforeWrite = {});

}  // namespace roost::claude
