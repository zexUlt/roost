#pragma once

#include <QByteArray>
#include <QLoggingCategory>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>

namespace roost {

// The level of a line of a backend's stderr, from the sd-daemon prefix
// (sd-daemon(3)): "<0>" to "<7>" at the start of the line.
enum class EStderrLevel {
    Debug,
    Info,
    Warning,
    Critical,
};

struct StderrLine {
    EStderrLevel Level = EStderrLevel::Info;
    QByteArray Text;
};

// "<0>" to "<2>" (emerg, alert, crit) and "<3>" (err) are Critical: roostd
// never ends itself for a line of a child, so no line is fatal. "<4>" is
// Warning, "<5>" and "<6>" Info, "<7>" Debug. A line without a prefix is Info.
// The prefix is not part of the text.
StderrLine ParseStderrLine(QByteArrayView line);

// What a backend wrote to its stderr, as records of the category
// roost.plugin.<id> through Qt's logging, so that the handler writes them to
// roostd.log in its format and counts them (logs.counts). Feed() takes the
// bytes as they come; a line is a record when its newline comes. Not thread
// safe: the Backend's thread.
//
// Per backend: no more than MAX_LINES_PER_WINDOW records in a WINDOW (the
// window begins with its first record); the lines after that are counted and
// told as one warning "N lines dropped" when the window ends. A line of more
// than MAX_LINE_BYTES is cut, the rest of it is dropped.
class BackendStderr : public QObject {
    Q_OBJECT

public:
    static constexpr qsizetype MAX_LINE_BYTES = 64 * 1024;
    static constexpr int MAX_LINES_PER_WINDOW = 200;
    static constexpr std::chrono::milliseconds WINDOW{1000};
    // Ends a line that was cut.
    static constexpr const char* CUT_MARK = " [line cut]";

    explicit BackendStderr(const QString& pluginId, QObject* parent = nullptr);

    void Feed(const QByteArray& bytes);

    // The process is gone: the last line without a newline is a record, and
    // the lines dropped so far are told.
    void Finish();

private:
    void Line(QByteArray line);
    void Write(const StderrLine& line);
    void ReportDropped();

    QByteArray CategoryName_;
    QLoggingCategory Category_;
    QByteArray Buffer_;
    // After a line was cut: bytes up to the next newline are dropped.
    bool Skipping_ = false;
    int Lines_ = 0;
    qint64 Dropped_ = 0;
    QTimer WindowTimer_;
};

}  // namespace roost
