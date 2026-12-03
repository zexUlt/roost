#pragma once

#include <QString>

namespace roost::notifications {

// One line on stderr with the prefix "<4>" (warning), which roostd logs as a
// warning of the plugin: what a user of the plugin needs to see, such as a bad
// field of the settings. The message is one line: a second one would have no
// prefix and be logged as info.
void Warn(const QString& message);

}  // namespace roost::notifications
