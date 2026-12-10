#pragma once

#include <QByteArrayView>
#include <QString>
#include <QtTypes>

#include <cstddef>
#include <vector>

namespace roost::logs {

// The level letter of a line, in the order of the filter: a line the parser
// does not know (no time, pid or level: the raw stderr of a backend in
// roostd.log) is None, below Debug.
enum class Level : quint8 { None, Debug, Info, Warning, Critical, Fatal };

// The file a line came from.
enum class Source : quint8 { Roost, Roostd };

inline constexpr int SOURCE_COUNT = 2;

// The file name of a source in the log directory.
const char* SourceFileName(Source source);
// "roost" or "roostd", the value of the role `source`.
QString SourceName(Source source);

// The letter of a level (D, I, W, C, F), or an empty string for None.
QString LevelLetter(Level level);
// The level of a letter, None for anything else.
Level LevelFromLetter(QStringView letter);

// A file as the system knows it: the device and the inode. A rotation is
// another file at the same path, and an inode alone may be the same number on
// another device.
struct FileKey {
    quint64 Device = 0;
    quint64 Inode = 0;

    bool operator==(const FileKey&) const = default;
};

// One record of a log file, as ParseLogLine reads it.
struct LogLine {
    // Milliseconds since the epoch, or -1 for a line with no time.
    qint64 TimeMs = -1;
    qint64 Pid = 0;
    Level Severity = Level::None;
    Source Origin = Source::Roost;
    // Empty for the category "default" (and for a raw line).
    QString Category;
    // The message, unescaped; a raw line is kept whole.
    QString Text;
    // Where the line stands among the lines of the other file: the time of the
    // line, or for a raw line the time of its neighbour in the same file. Not
    // shown anywhere.
    qint64 OrderMs = 0;
    // The file the reader found the line in: the model takes the lines of a
    // truncated file out by it. Zero for a line that did not come from a file.
    FileKey File;
};

// What the line weighs in the ring: the bytes of its text and category as
// QString holds them (two per UTF-16 unit). The ring is bounded by this as well
// as by the number of lines.
inline qint64 TextBytes(const LogLine& line) {
    return (line.Text.size() + line.Category.size()) *
           static_cast<qint64>(sizeof(QChar));
}

// Cuts the text of a line whose TextBytes is over `maxBytes` so that it weighs
// at most that (not in the middle of a surrogate pair). A line that is longer
// than the whole ring is shown cut, not left out.
void CutToBytes(LogLine& line, qint64 maxBytes);

// Cuts the lines that are over `maxBytes` alone (CutToBytes), then drops the
// oldest lines (the front) until at most `maxLines` lines of at most
// `maxBytes` of TextBytes together are left: the newest line always stays.
void TrimToRing(std::vector<LogLine>& lines, size_t maxLines, qint64 maxBytes);

// Reads one line of a log file, without its newline, written by the pattern of
// roost::LOG_MESSAGE_PATTERN (src/core/log_sink.hpp,
// design.md §4):
//
//   <yyyy-MM-ddTHH:mm:ss.zzz> pid=<pid> <D|I|W|C|F> [<category>: ]<message>
//
// The message is unescaped (\\, \n and \r). The category is the text up to the
// first ": " when it has no space, so a message of the category "default" that
// starts like one ("failed: x") reads as the category "failed". A line that
// does not have this shape is kept whole as the text, Level None. The plugin
// does not link roost core, so this is its own reader of the format; a test
// holds it to FormatLogLine.
LogLine ParseLogLine(QByteArrayView line, Source source);

// What the model shows: every part that is set must match.
struct LogFilter {
    // Lines of at least this level; None lets every line in, raw ones too.
    Level MinLevel = Level::None;
    bool HasOrigin = false;
    Source Origin = Source::Roost;
    // Empty: any category. Otherwise the category of the line, exactly.
    QString Category;
    // Empty: any text. Otherwise a case-insensitive part of the text.
    QString Text;

    bool Matches(const LogLine& line) const;
    bool IsEmpty() const;
};

}  // namespace roost::logs
