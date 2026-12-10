#pragma once

#include <QByteArray>
#include <QString>

#include "core/log_sink.hpp"

namespace roost {

// What happens to a message after the sink has it.
enum class LogPassOn {
    // Nothing: the sink is where the message ends up (roostd, whose fd 2 is its
    // log file).
    No,
    // The handler that was installed before goes on with it: Qt's default one
    // if none (stderr, and os_log on macOS or journald on Linux, as Qt decides;
    // the window, whose log file is not its stderr). Qt 6.12 hands its default
    // handler over, so these sinks are kept (checked for os_log on macOS).
    ToPreviousHandler,
};

// Installs a Qt message handler that counts every message and writes its line
// (FormatLogLine) to `sink`, then does what `passOn` says. The sink and the
// handler are never taken down by the process itself: the sink is on the heap
// and nothing deletes it at exit, so a thread that logs while the process ends
// finds both valid. Only UninstallLogHandler (tests) removes them, and no
// thread may log meanwhile. A second call keeps the handler installed and
// swaps the sink and `passOn` together (a record sees the pair of one call,
// never the sink of one and the `passOn` of the other), so a thread that logs
// meanwhile loses no count, and its record reaches the old pair or the new one,
// whole. The old pair is not deleted then, its sink included (a thread may be
// inside the handler with it): it stays open until UninstallLogHandler. The
// first call has one gap: Qt returns the previous handler only as it swaps ours
// in, so a record that another thread logs in between is printed to stderr
// instead of going to the previous handler (the processes make the first call
// before they start threads). The message pattern is the caller's to set
// (InstallLogMessagePattern).
void InstallLogHandler(LogSink sink, LogPassOn passOn);

// Counts every message and leaves the rest to the handler that was installed
// before (stderr by default): no sink, no line of its own. For a process whose
// records go where they went before and still have to be counted (roostd
// without --log). Taken down by UninstallLogHandler, as InstallLogHandler is.
void InstallLogCounting();

// How many warnings and errors the handler has counted since it was first
// installed; they stay when the handler is removed.
const LogCounter& InstalledLogCounts();

// Puts the previous handler back and closes the sink and the sinks that later
// calls replaced. For tests.
void UninstallLogHandler();

// The category of the records of a plugin: "roost.plugin.<id>", the one the
// plugin's native library logs under (sdk_host::Host::CategoryName).
QByteArray PluginLogCategory(const QString& pluginId);

// The records that the QML and JS files under `directory` write (console.*,
// which Qt files under "qml", and the warnings of the QML engine about the
// file, such as a ReferenceError, which it files under "default") are filed
// under `category` by the handler, in the line and for the handler that comes
// next. The category replaces whatever the record had: a LoggingCategory of
// the plugin's own is lost, and QT_LOGGING_RULES for roost.plugin.<id> do not
// apply to these records, as Qt filtered them under the original category
// before the handler. Both spellings of the directory are taken, as given and
// canonical, so a symbolic link in the path does not hide a file. A file that
// is not .qml, .js or .mjs is left alone. Qt gives the engine's warnings the
// file in Latin-1 (a "?" for a character beyond it), so the file is taken from
// the start of their message, which has the URL in full; a directory with any
// characters works. Any thread; a category has one
// directory, a second call for it replaces the first. The handler must be
// installed for it to apply.
void SetLogCategoryOfFiles(const QString& directory,
                           const QByteArray& category);

// Takes back what SetLogCategoryOfFiles set for `category`.
void DropLogCategoryOfFiles(const QByteArray& category);

}  // namespace roost
