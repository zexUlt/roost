#pragma once

#include <QString>
#include <QtTypes>

#include "core/log_sink.hpp"

class QQuickWindow;

namespace roost {

// roost.log in the directory of the socket (roost::protocol::SocketPath()).
QString WindowLogPath(const QString& socketPath);

// Installs a Qt message handler that writes every message to the log (the line
// of FormatLogLine) and counts it, then passes it on to the handler that was
// there (stderr by default). Call once, right after QGuiApplication is created.
// The message pattern is not set here: main() calls InstallLogMessagePattern
// (core/log_sink.hpp) first thing, before any thread and before Qt can log.
// Here only a check: if the pattern did not take, one warning on stderr, and
// the lines follow the pattern Qt has. If the file cannot be opened, warns once
// on stderr and installs the handler without a file (InstallLogCounting): the
// records are counted and passed on, none written. Returns whether it logs to a
// file.
bool InstallWindowLog(const QString& path,
                      qint64 rotateAbove = LogSink::ROTATE_ABOVE_BYTES);

// How many warnings and errors the window has logged since it started. The
// handler counts every message, whether or not the file opened.
const LogCounter& WindowLogCounts();

// Puts the previous handler back and closes the file. For tests; no other
// thread may log meanwhile.
void UninstallWindowLog();

// One info line: roost version, Qt runtime, OS, CPU architecture, QPA
// platform. Needs the QGuiApplication.
void LogWindowStartup();

// Adds the graphics API of `window` to the log once its scene graph is up.
void LogGraphicsApiWhenReady(QQuickWindow* window);

}  // namespace roost
