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
// Per backend: no more than MAX_LINES_PER_WINDOW records and
// MAX_BYTES_PER_WINDOW bytes of their text in a WINDOW (the window begins with
// its first record); the lines after that are counted and told as one warning
// "N lines dropped" (with the limit that was hit) when the window ends. A line
// that is not a record (a blank one, one of a level the category does not log)
// is neither counted nor opens the window. A line of more than MAX_LINE_BYTES
// is cut at a character, the rest of it is dropped.
class BackendStderr : public QObject {
    Q_OBJECT

public:
    static constexpr qsizetype MAX_LINE_BYTES = 64 * 1024;
    static constexpr int MAX_LINES_PER_WINDOW = 200;
    // 3 lines of the longest size (a cut line with CUT_MARK is 65547 bytes) or
    // 200 lines of 1.3 KiB fit a window; the
    // log takes no more than 256 KiB/s of text from a backend, and not the
    // 12.5 MiB/s that 200 lines of 64 KiB would be.
    static constexpr qsizetype MAX_BYTES_PER_WINDOW = 256 * 1024;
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
    bool IsEnabled(EStderrLevel level) const;
    void Write(const StderrLine& line);
    void ReportDropped();

    QByteArray CategoryName_;
    QLoggingCategory Category_;
    QByteArray Buffer_;
    // After a line was cut: bytes up to the next newline are dropped.
    bool Skipping_ = false;
    int Lines_ = 0;
    qsizetype Bytes_ = 0;
    qint64 Dropped_ = 0;
    // Which limit dropped a line of this window.
    bool LinesHit_ = false;
    bool BytesHit_ = false;
    QTimer WindowTimer_;
};

}  // namespace roost
