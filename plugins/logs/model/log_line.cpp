#include "logs/model/log_line.hpp"

#include <QDateTime>
#include <QTimeZone>

namespace roost::logs {

namespace {

constexpr int TIME_LENGTH = 23;
constexpr QByteArrayView PID_PREFIX = " pid=";

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

// The shape of the time without parsing it: 2026-11-20T14:05:01.123.
bool LooksLikeTime(QByteArrayView text) {
    if (text.size() != TIME_LENGTH) {
        return false;
    }
    for (int i = 0; i < TIME_LENGTH; ++i) {
        const char c = text[i];
        switch (i) {
            case 4:
            case 7:
                if (c != '-') return false;
                break;
            case 10:
                if (c != 'T') return false;
                break;
            case 13:
            case 16:
                if (c != ':') return false;
                break;
            case 19:
                if (c != '.') return false;
                break;
            default:
                if (!IsDigit(c)) return false;
        }
    }
    return true;
}

QString Unescape(QByteArrayView text) {
    const QString decoded = QString::fromUtf8(text);
    if (!decoded.contains(u'\\')) {
        return decoded;
    }
    QString out;
    out.reserve(decoded.size());
    for (qsizetype i = 0; i < decoded.size(); ++i) {
        const QChar c = decoded[i];
        if (c == u'\\' && i + 1 < decoded.size()) {
            const QChar next = decoded[i + 1];
            if (next == u'n') {
                out.append(u'\n');
                ++i;
                continue;
            }
            if (next == u'r') {
                out.append(u'\r');
                ++i;
                continue;
            }
            if (next == u'\\') {
                out.append(u'\\');
                ++i;
                continue;
            }
        }
        out.append(c);
    }
    return out;
}

LogLine Raw(QByteArrayView line, Source source) {
    LogLine result;
    result.Origin = source;
    result.Text = QString::fromUtf8(line);
    return result;
}

}  // namespace

const char* SourceFileName(Source source) {
    return source == Source::Roost ? "roost.log" : "roostd.log";
}

QString SourceName(Source source) {
    return source == Source::Roost ? QStringLiteral("roost")
                                   : QStringLiteral("roostd");
}

QString LevelLetter(Level level) {
    switch (level) {
        case Level::Debug:
            return QStringLiteral("D");
        case Level::Info:
            return QStringLiteral("I");
        case Level::Warning:
            return QStringLiteral("W");
        case Level::Critical:
            return QStringLiteral("C");
        case Level::Fatal:
            return QStringLiteral("F");
        case Level::None:
            break;
    }
    return {};
}

Level LevelFromLetter(QStringView letter) {
    if (letter == u"D") return Level::Debug;
    if (letter == u"I") return Level::Info;
    if (letter == u"W") return Level::Warning;
    if (letter == u"C") return Level::Critical;
    if (letter == u"F") return Level::Fatal;
    return Level::None;
}

LogLine ParseLogLine(QByteArrayView line, Source source) {
    // <time> pid=<digits> <letter> <rest>
    if (!LooksLikeTime(line.first(qMin<qsizetype>(line.size(), TIME_LENGTH))) ||
        !line.sliced(TIME_LENGTH).startsWith(PID_PREFIX)) {
        return Raw(line, source);
    }
    qsizetype at = TIME_LENGTH + PID_PREFIX.size();
    const qsizetype pidStart = at;
    qint64 pid = 0;
    while (at < line.size() && IsDigit(line[at]) && at - pidStart < 18) {
        pid = pid * 10 + (line[at] - '0');
        ++at;
    }
    // " <letter> " follows the pid, the second space even when the message is
    // empty.
    if (at == pidStart || at + 3 > line.size() || line[at] != ' ' ||
        line[at + 2] != ' ') {
        return Raw(line, source);
    }
    const Level level =
        LevelFromLetter(QString::fromLatin1(line.sliced(at + 1, 1)));
    if (level == Level::None) {
        return Raw(line, source);
    }
    // The shape is checked: the digits are read by hand, in local time as
    // QDateTime::fromString does. fromString costs tens of microseconds a line
    // (the first batch of 20 000 lines pays that 20 000 times); what stays is
    // toMSecsSinceEpoch below, the conversion of local time to UTC.
    const auto digits = [&line](int from, int count) {
        int value = 0;
        for (int i = from; i < from + count; ++i) {
            value = value * 10 + (line[i] - '0');
        }
        return value;
    };
    // The time is checked on its own: QDateTime(valid date, invalid time) is
    // valid in Qt 6 (midnight), so `T24:00:00.000` would pass for a time.
    const QDate date(digits(0, 4), digits(5, 2), digits(8, 2));
    const QTime clock(digits(11, 2), digits(14, 2), digits(17, 2),
                      digits(20, 3));
    if (!date.isValid() || !clock.isValid()) {
        return Raw(line, source);
    }
    const QDateTime time(date, clock, QTimeZone::LocalTime);
    if (!time.isValid()) {
        return Raw(line, source);
    }

    LogLine result;
    result.TimeMs = time.toMSecsSinceEpoch();
    result.OrderMs = result.TimeMs;
    result.Pid = pid;
    result.Severity = level;
    result.Origin = source;
    QByteArrayView rest = line.sliced(at + 3);
    // "category: message": a category has no space and no colon.
    const qsizetype colon = rest.indexOf(": ");
    if (colon > 0 && rest.first(colon).indexOf(' ') < 0 &&
        rest.first(colon).indexOf(':') < 0) {
        result.Category = QString::fromUtf8(rest.first(colon));
        rest = rest.sliced(colon + 2);
    }
    result.Text = Unescape(rest);
    return result;
}

void CutToBytes(LogLine& line, qint64 maxBytes) {
    if (TextBytes(line) <= maxBytes) {
        return;
    }
    const qint64 room =
        maxBytes / static_cast<qint64>(sizeof(QChar)) - line.Category.size();
    qsizetype keep = static_cast<qsizetype>(std::max<qint64>(room, 0));
    if (keep > 0 && keep < line.Text.size() &&
        line.Text.at(keep - 1).isHighSurrogate()) {
        --keep;
    }
    line.Text.truncate(keep);
}

void TrimToRing(std::vector<LogLine>& lines, size_t maxLines, qint64 maxBytes) {
    qint64 bytes = 0;
    for (LogLine& line : lines) {
        CutToBytes(line, maxBytes);
        bytes += TextBytes(line);
    }
    size_t drop = 0;
    while (drop < lines.size() &&
           (lines.size() - drop > maxLines || bytes > maxBytes)) {
        bytes -= TextBytes(lines[drop]);
        ++drop;
    }
    lines.erase(lines.begin(),
                lines.begin() + static_cast<std::ptrdiff_t>(drop));
}

bool LogFilter::IsEmpty() const {
    return MinLevel == Level::None && !HasOrigin && Category.isEmpty() &&
           Text.isEmpty();
}

bool LogFilter::Matches(const LogLine& line) const {
    if (line.Severity < MinLevel) {
        return false;
    }
    if (HasOrigin && line.Origin != Origin) {
        return false;
    }
    if (!Category.isEmpty() && line.Category != Category) {
        return false;
    }
    return Text.isEmpty() || line.Text.contains(Text, Qt::CaseInsensitive);
}

}  // namespace roost::logs
